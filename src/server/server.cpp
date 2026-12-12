#include "server/server.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/param.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <libproc.h>
#endif

#include <algorithm>
#include <charconv>
#include <random>
#include <ctime>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

#include "link/bootstrap.h"
#include "link/mosh_link.h"
#include "policy/host.h"
#include "policy/limits.h"
#include "policy/stale.h"
#include "server/ai_check.h"
#include "server/ai_health.h"
#include "server/credits_book.h"
#include "server/one_home.h"
#include "server/usage_lookup.h"
#include "server/ai_readiness.h"
#include "server/bsky_call.h"
#include "server/builds.h"
#include "server/bus_inbox.h"
#include "server/config_repo.h"
#include "server/credentials.h"
#include "server/drain.h"
#include "server/driver_table.h"
#include "server/drivers.h"
#include "server/durable.h"
#include "server/flush_gate.h"
#include "server/harness_update.h"
#include "server/home.h"
#include "server/house.h"
#include "server/discord_call.h"
#include "server/mail_call.h"
#include "server/ui_call.h"
#include "server/window_call.h"
#include "server/ui_bundle_source.h"
#include "server/client_template.h"
#include "launch_mode.h"
#include "server/housekeeping_posix.h"
#include "server/pass.h"
#include "server/login_life.h"
#include "server/secret_files.h"
#include "server/secret_lines.h"
#include "server/service_manifest.h"
#include "server/service_process.h"
#include "server/sha256.h"
#include "server/signin_runner.h"
#include "server/start_order.h"
#include "server/supervise_state.h"
#include "server/swap.h"
#include "server/install.h"
#include "server/swap_record.h"
#include "server/test_seams.h"
#include "server/terminal_host.h"
#include "store/fs.h"
#include "store/store.h"
#include "sync/formats.h"
#include "sync/hub.h"
#include "sync/secrets.h"
#include "sync/ui_bundle.h"

extern char** environ;

namespace nexus::server {

namespace {

constexpr std::size_t kMaxLinks = 64;      // windows' links (mosh sessions) at once
constexpr int kControlTimeoutMs = 2000;     // for one request or reply on the control socket
constexpr int kMaxWaitMs = 1000;
constexpr int kUsagePollMs = 50;    // how soon a usage lookup in flight is looked at again
// The longest a stopping server waits for its windows to acknowledge that their sessions ended: an acknowledgement
// takes one round trip, which on loopback or a tailnet is well under it (chosen, not measured past that).
constexpr int kLinkShutdownMs = 500;
constexpr std::uint64_t kWaitProgressMs = 1000;    // how often a start waiting for the store's lock says so
constexpr const char* kSocketName = "server.sock";  // the control socket, in the server's directory

volatile sig_atomic_t gStop = 0;

void onSignal(int) {
    gStop = 1;
}

// This machine's host name, as gethostname gives it; empty when it fails (serverMachine() cuts it short).
std::string hostName() {
    char name[256] = {};
    if (gethostname(name, sizeof name - 1) != 0) {
        return std::string();
    }
    return std::string(name);
}

// Milliseconds on the steady clock: the drivers' deadlines.
Millis nowMs() {
    return static_cast<Millis>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

// Milliseconds since 1970 on the system's clock: a stored login's age (server/login_life.h), against its file's time.
long long wallMs() {
    return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}

// How often the stored logins' ends are checked: an hour, so a notice is at most an hour late against days of warning.
// How often the renewer looks at each account in use; the helper says whether its login is due (half its life).
constexpr Millis kRenewCheckMs = 60ULL * 1000;
// Renewals deferred in a row (the endpoint unreachable, or refusing for now) before the account's sessions are told.
constexpr int kRenewDeferredTell = 5;

// A harness update's canary (server/harness_update.h Ports::canary): every AI on `harness` checked by its driver's
// --check as the drivers file runs it now, never as far as the provider; defined with the checks below.
bool harnessCanary(const Paths& p, const std::string& name, std::vector<harness::Ready>* ais, std::string* why);
std::string fileText(const std::string& path);

// The first `program` on `path` that can be run, or "".
std::string onPath(const std::string& program, const std::string& path) {
    std::size_t at = 0;
    while (at <= path.size()) {
        std::size_t end = path.find(':', at);
        if (end == std::string::npos) end = path.size();
        const std::string dir = path.substr(at, end - at);
        if (!dir.empty() && dir.front() == '/') {
            const std::string candidate = dir + "/" + program;
            if (::access(candidate.c_str(), X_OK) == 0) return candidate;
        }
        at = end + 1;
    }
    return {};
}

std::string errnoText(const std::string& what) {
    return what + ": " + std::strerror(errno);
}

// claudeOwnEmail with the server's own environment: CLAUDE_CONFIG_DIR when it is set, else the server's home.
std::string ownClaudeEmailNow(const std::string& home) {
    const char* configDir = std::getenv("CLAUDE_CONFIG_DIR");
    return claudeOwnEmail(home, configDir != nullptr ? configDir : "");
}

// The digest of an account's stored verified Claude login (empty: none): only to tell whether it changed.
std::string verifiedStoreDigest(const std::string& accountDir) {
    std::ifstream file(accountDir + "/verified-claude.json", std::ios::binary);
    if (!file) return {};
    std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::string digest = sha256Hex(bytes);
    sync::wipeBytes(bytes);
    return digest;
}

// The verified Claude helper in `dir`, this program's own folder, when it is the helper this program was built with
// (builds::helperOfBuild), else none and why, said loudly. Only ever this program's own folder: a placed build's helper
// is held to that build's manifest (server/ai_check.h canaryOfBuild), never to this program's digest.
health::Helper helperOfThisBuild(const std::string& dir) {
    health::Helper helper;
    helper.path = builds::helperOfBuild(dir, NEXUS_CLAUDE_AUTH_SHA256, &helper.refused, "this program was built with");
    if (helper.path.empty()) {
        std::fprintf(stderr, "nexus-server: %s\n", helper.refused.c_str());
    } else {
        helper.refused.clear();
    }
    return helper;
}

// The user on the other end of a connected Unix socket: getpeereid on macOS, SO_PEERCRED on Linux.
bool peerUid(int fd, uid_t* uid) {
#if defined(__APPLE__)
    gid_t gid = 0;
    return getpeereid(fd, uid, &gid) == 0;
#else
    ucred cred{};
    socklen_t size = sizeof cred;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) != 0 || size != sizeof cred) {
        return false;
    }
    *uid = cred.uid;
    return true;
#endif
}

bool socketAddress(const std::string& path, sockaddr_un* addr) {
    std::memset(addr, 0, sizeof *addr);
    addr->sun_family = AF_UNIX;
    if (path.size() >= sizeof addr->sun_path)
        return false;
    std::memcpy(addr->sun_path, path.c_str(), path.size() + 1);
    return true;
}

// Binds `sock` to `name` in the directory held by `dir`, whatever path that directory has now: on Linux through the
// descriptor's /proc link, on macOS (which has no bind relative to a directory) by changing into it for the call and
// back (by `path`, the name the server was given, only when the working directory cannot be opened to come back to).
// False, with why, on failure; the working directory is always put back.
bool bindIn(int sock, int dir, const char* name, const std::string& path, std::string* why) {
#if defined(__APPLE__)
    const int here = ::open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (here < 0) {
        sockaddr_un byPath;
        if (!socketAddress(path, &byPath) ||
                bind(sock, reinterpret_cast<const sockaddr*>(&byPath), sizeof byPath) != 0) {
            *why = std::strerror(errno);
            return false;
        }
        return true;
    }
    sockaddr_un addr;
    socketAddress(name, &addr);
    bool bound = false;
    if (fchdir(dir) != 0) {
        *why = errnoText("cannot change into the server's directory");
    } else {
        bound = bind(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == 0;
        if (!bound) {
            *why = std::strerror(errno);
        }
        if (fchdir(here) != 0) {
            std::fprintf(stderr, "nexus-server: %s\n", errnoText("cannot change back to the working directory").c_str());
        }
    }
    close(here);
    return bound;
#else
    (void)path;
    sockaddr_un addr;
    if (!socketAddress("/proc/self/fd/" + std::to_string(dir) + "/" + name, &addr)) {
        *why = "the server directory's descriptor path is too long";
        return false;
    }
    if (bind(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) {
        *why = std::strerror(errno);
        return false;
    }
    return true;
#endif
}

// A connection to the control socket, or -1 with errno set.
int connectControl(const std::string& path) {
    sockaddr_un addr;
    if (!socketAddress(path, &addr)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    if (connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) {
        const int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

bool readLine(int fd, std::string* line, int timeoutMs);
bool writeAll(int fd, const std::string& s);

// The question a start (and `new`) asks the control socket, and the one answer that counts as a server serving: a
// connection alone does not, as a server that has accepted `stop` still holds its socket until its loop ends (and the
// kernel accepts connections on it meanwhile), and then closes it with them unanswered.
constexpr const char* kStatusRequest = "status";
constexpr const char* kServingReply = "SERVING";
// The wait for that answer: past one connection's read (kControlTimeoutMs) that a serving server may be in.
constexpr int kStatusReplyMs = 3000;

// Whether a server answers on `socket` that it serves: SERVING; or, from a server from before this question (which
// takes no store lock and knows no `status`), the refusal it gives every request it does not know, which it gives only
// from its serving loop, as it accepts nothing once it has accepted `stop`. Anything else (no socket, no connection, no
// reply in kStatusReplyMs, the connection closed unanswered, any other line) is not serving.
bool serving(const std::string& socket) {
    const int fd = connectControl(socket);
    if (fd < 0) {
        return false;
    }
    std::string reply;
    const bool replied = writeAll(fd, std::string(kStatusRequest) + "\n") && readLine(fd, &reply, kStatusReplyMs);
    close(fd);
    return replied && (reply == kServingReply || reply.rfind("ERROR unknown request", 0) == 0);
}

// One line from fd, without its newline, within the timeout. False on timeout, error or end before a newline.
bool readLine(int fd, std::string* line, int timeoutMs) {
    line->clear();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0)
            return false;
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, static_cast<int>(left)) <= 0)
            continue;
        char c;
        const ssize_t n = read(fd, &c, 1);
        if (n <= 0)
            return false;
        if (c == '\n')
            return true;
        if (line->size() > 4096)
            return false;
        line->push_back(c);
    }
}

bool writeAll(int fd, const std::string& s) {
    std::size_t at = 0;
    while (at < s.size()) {
        const ssize_t n = write(fd, s.data() + at, s.size() - at);
        if (n <= 0)
            return false;
        at += static_cast<std::size_t>(n);
    }
    return true;
}

// The directory: made 0700 if missing; it must be a directory this user owns, and it is set to 0700.
bool ensureDir(const std::string& dir, std::string* why) {
    if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
        *why = errnoText("cannot make " + dir);
        return false;
    }
    struct stat st;
    if (lstat(dir.c_str(), &st) != 0) {
        *why = errnoText("cannot read " + dir);
        return false;
    }
    if (!S_ISDIR(st.st_mode) || st.st_uid != getuid()) {
        *why = dir + " is not a directory of this user's; move it aside";
        return false;
    }
    if ((st.st_mode & 0777) != 0700 && chmod(dir.c_str(), 0700) != 0) {
        *why = errnoText("cannot set " + dir + " to mode 0700");
        return false;
    }
    return true;
}

// The server's home: ~/.nexus first, when the directory is the default under it, then the directory itself.
bool ensureHome(const Paths& p, std::string* why) {
    return (p.top.empty() || ensureDir(p.top, why)) && ensureDir(p.dir, why);
}

// The server's config: none is fine; a malformed line stops the server, naming the file and the line; an unknown key
// is logged.
bool readConfig(const std::string& path, ServerSettings* settings, std::string* why) {
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) {
            return true;
        }
        *why = errnoText("cannot read " + path) + "; make it readable by you, or remove it";
        return false;
    }
    std::string text;
    char buf[4096];
    for (;;) {
        const ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            *why = errnoText("cannot read " + path);
            close(fd);
            return false;
        }
        if (n == 0) {
            break;
        }
        text.append(buf, static_cast<std::size_t>(n));
    }
    close(fd);
    std::vector<std::string> warnings;
    const bool ok = readServerConfig(text, path, settings, &warnings, why);
    for (const std::string& w : warnings) {
        std::fprintf(stderr, "nexus-server: %s\n", w.c_str());
    }
    return ok;
}

// A number of 1 to `digits` decimal digits, from 1.
bool positive(const std::string& num, std::size_t digits, std::uint64_t* out) {
    if (num.empty() || num.size() > digits || num.find_first_not_of("0123456789") != std::string::npos) {
        return false;
    }
    *out = std::strtoull(num.c_str(), nullptr, 10);
    return *out != 0;
}

// One window's link: a mosh session, with the client it named. (The sessions with AIs are the hub's.)
struct Link {
    std::uint64_t id;
    std::string client;     // empty: a session that did not name its client
    std::string version;    // Hello.version stated on connect; empty if before 1.0.27 or no Hello
    std::unique_ptr<link::ServerSession> link;
    std::string signIn;     // the claim token its window claims sign-ins by (sync/signin.h): its state carries their URLs
    // Made by the server's owner: true only when the `new` that asked for it came over the control socket from a
    // process of the server's own user (control() checks the peer's credentials and refuses every other request). A
    // terminal runs a shell as that user, so its actions are taken only from such a link (server/terminal_book.h).
    bool owner = false;
    // Whether its state carries the server's client UI bundle (sync/ui_bundle.h): its window's Hello said it takes
    // one and which it has, and once the two differ it is carried for the life of the link (models/UiBundle.tla).
    sync::UiBundleLink ui{};
    // Taken once when the link opens. A publisher never changes an already linked window.
    std::shared_ptr<const std::string> clientTemplate{};
    bool takesCalls = false;
    bool takesTemplate = false;
    WindowCall call{};
};

class Server : private StartSteps, private PassSteps {
public:
    explicit Server(const Paths& p) : paths_(p) {}
    ~Server() override {
        // Join background file/discord workers in drivers_ before closing dirFd_.
        drivers_.reset();
        if (dirFd_ >= 0) {
            close(dirFd_);
        }
    }
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;
    int run();

private:
    // The start's steps (server/start_order.h), each taken through take_step.
    StartOrder::Outcome probe(std::string* why) override { return probeControl(why); }
    StartOrder::Outcome open(bool unlocked, std::string* why) override;
    StartOrder::Outcome listen(std::string* why) override { return listenControl(why); }
    StartOrder::Outcome restore(std::string* why) override {
        return restoreAll(why) ? StartOrder::Outcome::Ok : StartOrder::Outcome::Failed;
    }
    void pause(std::uint64_t ms) override { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
    std::uint64_t now_ms() override { return static_cast<std::uint64_t>(nowMs()); }

    // One pass's steps (server/pass.h, models/LoopPass.tla), each taken through take_pass_step.
    void tick() override;
    PassOrder::Outcome wait(std::string* why) override;
    PassOrder::Outcome hold(bool holdDrivers, std::string* why) override;
    PassOrder::Outcome apply(std::string* why) override;
    PassOrder::Outcome flush(std::string* why) override;
    void release() override;
    void state() override;

    struct Pass {
        std::vector<pollfd> fds;
        std::vector<std::size_t> owner;
        std::size_t linkFds = 0;
        bool busRosterRefreshed = false;
    };
    Pass pass_;

    StartOrder::Outcome openStore(std::string* why);
    StartOrder::Outcome probeControl(std::string* why);
    StartOrder::Outcome listenControl(std::string* why);
    bool restoreAll(std::string* why);
    // The control socket's file removed, only when its name still names the socket this process bound (its device
    // and inode, taken at the bind): never another server's, made at that name after this one's was moved or removed.
    void unlinkOwnSocket();
    // The server's directory, held by descriptor from the start (after it is made) to the end: the socket is bound,
    // checked, changed and removed in it, and the config repository and the drivers file are found through it, so a
    // directory moved aside while the server runs keeps everything this server does in one directory.
    int dirFd_ = -1;
    std::string dirNow(const std::string& name) const;
    // The control socket in the held directory, by its present path; by the name the server was given when that path
    // is too long for a Unix socket's address.
    std::string socketNow() const {
        const std::string now = dirNow(kSocketName);
        sockaddr_un addr;
        return socketAddress(now, &addr) ? now : paths_.socket;
    }
    bool bound_ = false;
    dev_t socketDev_ = 0;
    ino_t socketIno_ = 0;
    void control(int fd);
    // Sessions `nexus-server stop-turn` asked to stop: applied as stop actions in the next pass's batch, as a window's
    // Command-Escape is, so the stop takes the one path every stop takes (Hub::apply, Drivers::stop).
    std::vector<sync::SessionId> controlStops_;
    bool endDrivers();
    std::size_t shutDownLinks();
    void configApply(int fd, const std::string& request);
    bool reloadServices();
    Paths paths_;
    std::unique_ptr<ServiceProcesses> services_;
    std::string serviceProblem_;
    // The Redis of the sprint this server runs (sprintBusAddress), read with each services.json: with prefixed names the
    // AIs with no bus listener of their own are hooked there, so that nova-sprint finds them on the bus.
    std::string sprintBus_;
    void refreshSubscriptionUsage(bool startNew);
    std::optional<nexus::Command> usageCommand(const accounts::Account& slot, std::string* why);
    // The usage lookups in flight, by account: one each, with the login it was started for (a result for a slot whose
    // email or provider changed meanwhile says nothing).
    struct UsageLookup {
        std::future<CommandResult> result;
        std::string email;
        std::string provider;
    };
    std::map<std::string, UsageLookup> usageLookups_;
    bool usageChanged_ = false;     // a lookup's end changed what a window gets: the pass says so (apply)
    // Keeping each harness up to date (server/harness_update.h, docs/harness-updates.md): the book, kept in
    // harness-updates in the server's directory, and the one step that runs at a time, on a thread of its own.
    harness::Engine updates_;
    struct UpdateRun {
        std::string harness;
        harness::StepKind kind = harness::StepKind::Look;
        std::string refreshGeneration;
        std::future<harness::CheckResult> check;
        std::future<harness::Result> update;
    };
    std::optional<UpdateRun> updateRun_;
    Millis nextUpdateLook_ = 0;
    std::string updatePolicyWhy_;   // the last policy failure said, so it is said once
    std::set<std::string> unpinnable_;   // updates waiting for a drivers line naming the program (said once)
    std::string refreshGeneration_;
    std::map<std::string, std::string> sessionChecks_;  // captured when a driver starts
    void requestHarnessUpdate(sync::SessionId session);
    void serveUpdates(Millis now);
    void loadUpdates();
    void saveUpdates();
    std::optional<harness::Policy> updatePolicy();   // none: the policy failed (nothing is checked or installed)
    std::string verifiedHelper_;
    std::string verifiedHelperRefused_;   // why this build's helper was refused at the start (helperOfThisBuild)
    std::string authClaude_;
    // The server's renewer of verified Claude logins (docs/secrets.md "Renewing a Claude login", models/Renewal.tla):
    // one helper run at a time, each account looked at every kRenewCheckMs while a driver runs on it. Drivers never
    // renew. The helper decides whether the login is due; the last outcome told of each account, so a held one is
    // said once.
    void renewLogins(Millis now, bool startNew);
    std::future<CommandResult> pendingRenew_;
    std::string renewing_;
    std::map<std::string, Millis> nextRenew_;
    std::map<std::string, std::string> renewTold_;
    // Accounts whose driver's token was refused while the store holds a login: renewed now (--now). renewingNow_: the
    // run in flight is one.
    RenewAsked renewAsked_;
    bool renewingNow_ = false;
    std::map<std::string, int> renewDeferred_;
    // The stored login's digest when the run in flight started: an interrupted or revoked answer about a login a
    // sign-in has since replaced is of no login now.
    std::string renewingStore_;
    std::unique_ptr<store::Fs> fs_;
    std::unique_ptr<store::Fs> secretFs_;
    std::unique_ptr<AccountFiles> secretFiles_;
    // The stored logins' ends (server/login_life.h), checked at the start and each hour after.
    LoginWatch loginWatch_;
    Millis nextLoginCheck_ = 0;
    void checkLogins();
    // The timers and limits the policy owns (policy/limits.h, docs/policy.md "Server timers and limits"): read again each
    // second from the policy, so an applied edit takes effect with no restart; a refused edit leaves the values in use
    // and is said once. pushLimits gives them to every part that holds a timer.
    policy::LimitsSource limits_{
        [this](std::string& why) { return hub_ ? hub_->serverLimitsJson(why) : std::string("{}"); },
        [](const std::string& why) {
            std::fprintf(stderr, "nexus-server: policy: %s; the limits in use stay as they were\n", why.c_str());
        }};
    std::uint64_t limitsPushed_ = 0;
    void pushLimits();
    void refreshLimits();
    // The client UI bundle (server/ui_bundle_source.h): read again when its file changed, at most once a second, and
    // every link's state made again when it did. A link's state is the hub's for its window with that bundle when the
    // link carries it (stateOf).
    void refreshUiBundle();
    sync::Sessions stateOf(Link& l);
    std::unique_ptr<UiBundleSource> uiBundle_;
    std::uint64_t nextUiBundleMs_ = 0;
    // The secret dialog's effects (docs/secrets.md): each answer to its asker's driver, each log line to server.log.
    SecretLines secretLines_{[this](sync::SessionId id, const std::string& line) {
                                 if (drivers_) {
                                     drivers_->tellSecret(id, line);
                                 }
                             },
                             [](const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); }};
    DurableStore store_;
    std::unique_ptr<Drivers> drivers_;
    std::unique_ptr<sync::Hub> hub_;
    // The terminals' shells (server/terminal_host.h, docs/terminals.md), from the start to the stop.
    std::unique_ptr<TerminalHost> terminals_;
    void publishTerminals() { hub_->setTerminals(true, terminals_->epoch(), terminals_->views()); }
    std::unique_ptr<BusInbox> bus_;
    Millis nextBusRefresh_ = 0;
    std::unique_ptr<ConfigRepo> config_;
    // In-app sign-in's processes (server/signin_runner.h): `claude setup-token` per flow a window claims.
    std::unique_ptr<SignInRunner> signIns_;
    void openSignIn(const std::string& host);
    void signInRequest(int fd, const std::string& account);
    // The AI health check (server/ai_health.h): each AI's readiness, checked at the start, at each change of what a
    // check looks at (ais.json, accounts.json, the drivers file, a sign-in), on `check-ais`, and again from time to
    // time for what the server cannot see change (a privacy grant), and carried to the windows.
    ReadinessBook book_;
    std::unique_ptr<health::Probes> probes_;
    std::map<std::string, std::string> healthPrints_;      // by AI: the inputs its last check looked at
    std::map<std::string, health::Subject> probing_;       // by AI: the subject of the check running
    std::map<std::string, std::string> healthHarness_;     // by AI: its harness at the last scan
    std::set<std::string> healthAdmin_;                    // the AIs that were admin (isAdmin) at the last scan
    Millis nextHealthScan_ = 0;
    // nexus keeps house (server/housekeeping.h, docs/housekeeping.md): the run's schedule, the settings the policy last
    // gave and when, and the run going now (its process, started by houseStart).
    std::optional<housekeeping::Schedule> houseSchedule_;
    housekeeping::Settings houseSettings_;
    std::string houseProblem_;
    std::int64_t houseSettingsAt_ = -1;
    pid_t housePid_ = -1;
    bool houseServe();
    bool houseRefresh(std::int64_t now);
    bool houseStart(const std::string& reason, bool dryRun, std::string* why);
    void houseEnd();
    void houseAdopt(std::int64_t now);
    int houseWaitMs() const;
    std::string machine_, host_;
    bool healthServe(Millis now);
    void healthScan(Millis now);
    bool healthFinish(const Ticket& ticket, const Verdict& verdict, Millis now);
    bool healthPublish();
    void healthReply(int fd, const std::string& request);
    // The house (server/house.h, docs/house.md): the rough edges and the asked rounds, its pass each kHousePassMs.
    std::unique_ptr<house::House> house_;
    Millis nextHousePass_ = 0;
    static constexpr Millis kHousePassMs = 60'000;
    driver::BusResult houseCall(const std::string& ai, const std::string& harness, const driver::House& h);
    driver::BusResult versionCall(const driver::House& h) const;
    std::variant<driver::BusResult, std::function<driver::BusResult()>> mailCall(
        const std::string& ai, bool admin, const driver::MailCall& call);
    policy::Host mailPolicy_{"server"};
    policy::Host bskyPolicy_{"server"};
    std::variant<driver::BusResult, std::function<driver::BusResult()>> bskyCall(
        const std::string& ai, bool admin, const driver::BskyCall& call);
    bool housePass(Millis now);
    std::set<std::string> houseRefused_;   // the messages whose wait is logged, once each
    std::string sourceCommit_;
    ServerSettings settings_;
    std::vector<Link> links_;
    std::vector<SwapClient> swappedClients_;
    std::uint64_t nextId_ = 1;
    // A redial can resend a numbered reply from a previous server. Start in a fresh
    // range each run, and never reuse an id across links in the same run.
    std::uint64_t nextCall_ = (std::uint64_t(std::random_device{}()) << 32) | 1;
    bool callChanged_ = false;
    std::string beginUi(sync::SessionId session, pid_t pid, std::uint64_t window, const std::string& ai,
                        const driver::House& h);
    void endUi(Link& link, const std::string& answer, const std::string& error);
    int listen_ = -1;
    bool stopping_ = false;
    // The stop was a handover's (`handover-stop`): the server exits as a drained one does (kDrainExit), leaving
    // supervise/stopped alone, so the supervisor starts the build the handover switched to.
    bool handoverStop_ = false;
    Drain drain_;

    // The swap (server/swap.h, docs/builds.md "The swap"). In the image before: the build `swap <hash>` asked for and
    // accepted, exec'd at the next swap point (swapTarget_ and its binary). In the image swapped to (serve --swap): the
    // record it adopts, read before anything else, and its text (for an exec back while the start can still go back).
    std::string swapTarget_;
    std::string swapBinary_;
    std::uint64_t swapDeadline_ = 0;  // when a swap asked is given up with no swap point (the drain's limit)
    SwapCheck swapCheck_;             // the target's read-back, off the loop (server/swap.h)
    std::optional<SwapRecord> adopting_;
    std::string adoptingText_;
    SwapPoint swapPoint() const;
    // At a swap point: the control socket closed and removed, the bus listeners and the windows' links ended, the
    // record written, close-on-exec cleared on what it carries, and the target exec'd. Returns only when the exec
    // failed: then this image says why, listens again and drains, and nothing it runs has ended.
    void swapNow();
    // The image swapped to cannot take the record: the binary it came from is exec'd back with it (--swap-back), or,
    // when this image is that one already, it ends. Returns the exit status when neither exec happens.
    int refuseSwap(const std::string& why);
    void makeBus();
};

StartOrder::Outcome Server::open(bool unlocked, std::string* why) {
    if (unlocked) {
        *why = "an unlocked open is the trace binding's fault, never the server's";
        return StartOrder::Outcome::Failed;
    }
    return openStore(why);
}

// The store: its lock (exclusive, on its directory, never waiting on a writer), then its replay. Nothing else of the
// server is made yet, so nothing writes to the journal and no driver starts (server/start_order.h).
StartOrder::Outcome Server::openStore(std::string* why) {
    if (!fs_) {
        fs_ = store::make_posix_fs();
        // The test build alone puts the flush gate in front (server/test_seams.h); the shipped program, nothing.
        fs_ = seams::storeFs(std::move(fs_));
    }
    // An image swapped to takes the lock back from the descriptor the record names, and never takes it anew: the lock
    // was never let go of across the exec (docs/builds.md, "The swap").
    store::StoreOptions storeOptions;
    if (adopting_) storeOptions.inherited_lock = adopting_->storeLock;
    if (!store_.open(*fs_, dirNow("store"), why, storeOptions)) {
        return store_.busy() ? StartOrder::Outcome::Held : StartOrder::Outcome::Failed;
    }
    const store::OpenReport& r = store_.report();
    std::fprintf(stderr, "nexus-server: store %s: %s, %zu session%s, %llu record%s replayed, %llu bytes of torn tail "
        "cut; its lock (on the directory) held\n", paths_.store.c_str(), r.fresh ? "new" : "opened", store_.size(),
        store_.size() == 1 ? "" : "s", static_cast<unsigned long long>(r.records), r.records == 1 ? "" : "s",
        static_cast<unsigned long long>(r.cut_bytes));
    if (r.from_snapshot) {
        std::fprintf(stderr, "nexus-server: store %s: DAMAGED: the log was damaged inside records its snapshot "
            "already holds (a compaction stopped before it replaced the log); nothing was lost: the store opened from "
            "the snapshot (to record %llu), and the old log is kept in %s/%s (check the disk)\n",
            paths_.store.c_str(), static_cast<unsigned long long>(r.aside_last), paths_.store.c_str(),
            r.aside.c_str());
    } else if (r.aside_records > 0) {
        std::fprintf(stderr, "nexus-server: store %s: DAMAGED: the log held %llu whole record%s (to record %llu) "
            "past a damaged one, which could not be replayed; the cut bytes are kept in %s/%s, and the store goes on "
            "from the records before the damage (check the disk, and restore the store directory from a backup if "
            "those records matter)\n", paths_.store.c_str(), static_cast<unsigned long long>(r.aside_records),
            r.aside_records == 1 ? "" : "s", static_cast<unsigned long long>(r.aside_last), paths_.store.c_str(),
            r.aside.c_str());
    }
    if (r.migrated > 0) {
        std::fprintf(stderr, "nexus-server: store %s: its %llu AI tab%s read as session%s, one each, and "
            "written in the sessions format\n", paths_.store.c_str(), static_cast<unsigned long long>(r.migrated),
            r.migrated == 1 ? "" : "s", r.migrated == 1 ? "" : "s");
    }
    if (r.skipped > 0) {
        std::fprintf(stderr, "nexus-server: store %s: %llu unknown field%s or change%s from a later server skipped\n",
            paths_.store.c_str(), static_cast<unsigned long long>(r.skipped), r.skipped == 1 ? "" : "s",
            r.skipped == 1 ? "" : "s");
    }
    return StartOrder::Outcome::Ok;
}

// Everything over the store, made with its lock and the control socket both held: the drivers, the hub, the secret
// dialog, the accounts (whose adoption commits to the journal), and last the drivers restored (which may commit and
// start a driver for a queued prompt).
bool Server::restoreAll(std::string* why) {
    // The machine an AI's instance names to run here: the config's, else the short host name.
    const std::string host = hostName();
    const std::string machine = serverMachine(settings_.machine, host);
    if (machine.empty()) {
        std::fprintf(stderr, "nexus-server: this machine has no name (gethostname failed, and the config sets no "
            "machine), so no AI's instance runs here; set `machine <name>` in %s\n", paths_.config.c_str());
    }
    // Once per server, not once per AI start (docs/security.md, "The push guard"): the launcher is silent about it.
    {
        const std::string notice = pushGuardNotice(paths_.home + "/.nexus/server/push-guard", [](const std::string& p) {
            std::error_code ec;
            return std::filesystem::exists(p, ec);
        });
        if (!notice.empty()) std::fprintf(stderr, "%s\n", notice.c_str());
    }
    machine_ = machine;
    host_ = host;
    probes_ = std::make_unique<health::Probes>(health::posixProbes());
    if (!paths_.bin.empty()) {
        const health::Helper helper = helperOfThisBuild(paths_.bin);
        verifiedHelper_ = helper.path;
        verifiedHelperRefused_ = helper.refused;
    }
    const char* path = std::getenv("PATH");
    authClaude_ = settings_.claude.empty() ? claudeOnPath(path ? path : "/usr/bin:/bin") : settings_.claude;
    Drivers::Options driverOptions{paths_.drivers, paths_.home, Timing{}, nowMs,
                                                                  machine, host, true,
                                                                  [this] { return dirNow("drivers"); }, nullptr, {}, false,
                                                                  verifiedHelper_, authClaude_,
                                                                  paths_.bin.empty() ? "" : paths_.bin + "/nexus-roadmap",
                                                                  paths_.bin.empty() ? "" : paths_.bin + "/nexus-cairn",
                                                                  paths_.dir + "/cairn",
                                                                  paths_.bin.empty() ? "" : paths_.bin + "/nexus-reserve",
                                                                  paths_.dir + "/reserve",
                                                                  paths_.bin.empty() ? "" : paths_.bin + "/nexus-tools",
                                                                  paths_.bin.empty() ? "" : paths_.bin + "/nexus-sandbox",
                                                                  paths_.bin.empty() ? "" : paths_.bin + "/nexus-secrets",
                                                                  paths_.dir + "/vault",
                                                                  paths_.bin.empty() ? "" : paths_.bin + "/nexus-config",
                                                                  paths_.dir + "/fleet-config",
                                                                  paths_.bin.empty() ? "" : paths_.bin + "/nexus-sprint",
                                                                  paths_.dir + "/services.json"};
    // The nova-tools commands as MCP tools (tools/nova, docs/nova-tools.md).
    if (!paths_.bin.empty()) driverOptions.nova = paths_.bin + "/nexus-nova";
    driverOptions.buildHold = paths_.buildHold;
    driverOptions.build = paths_.build;     // named when a driver of the build before is retired at idle
    if (settings_.retireAtIdle) {   // the config names the harnesses whose drivers report all their live work
        driverOptions.retireAtIdle = std::set<std::string>(settings_.retireAtIdle->begin(), settings_.retireAtIdle->end());
    }
    // A usage limit's reset time is the harness's, in Unix seconds: held against the system clock (Supervisor::creditsHeld).
    driverOptions.sessionStarted = [this](const std::string& harness) {
        if (!refreshGeneration_.empty() && updates_.updater(harness)) {
            sessionChecks_[harness] = refreshGeneration_;
            nextUpdateLook_ = 0;
        }
    };
    driverOptions.wall = [] { return static_cast<std::uint64_t>(wallMs()); };
    driverOptions.notesDir = paths_.dir + "/notes";     // the wakes and the board (server/note_store.h)
    driverOptions.notesDirNow = [this] { return dirNow("notes"); };   // where the directory is when they are opened
    driverOptions.creditsBook = paths_.dir + "/credits";   // accounts out of credits, across a start (credits_book.h)
    // Whether a wake from another AI may start `ai`'s driver: its notify filter's wake-from-others kind, kept in the store.
    driverOptions.wakesFromOthers = [this](const std::string& ai) {
        return hub_ == nullptr || (hub_->notifyOff(ai) & sync::bit(sync::NoteKind::WakeFromOthers)) == 0;
    };
    // A native send to an AI outside Nexus goes on the message bus as its AI (server/bus_relay.h).
    driverOptions.busRun = runCommandWithInput;
    // The house: the source of the build this server runs, if it holds one, and the AIs' rough edges and answers in
    // <dir>/house (docs/house.md). A build tree has no source; the rest works the same.
    {
        const house::Source source = house::readSource(paths_.build.empty() ? std::string() :
                                                       builds::folderOfProgram(paths_.self), paths_.build);
        // Where the directory is at each write (dirNow): a moved server keeps its house there, never at the old name.
        house_ = std::make_unique<house::House>([this] { return dirNow("house"); }, house::posixDisk(), source);
        std::string houseWhy;
        if (!house_->load(static_cast<std::uint64_t>(wallMs()), &houseWhy)) {
            std::fprintf(stderr, "nexus-server: house: %s; nexus_rough_edge and nexus_asked are off until it reads\n",
                houseWhy.c_str());
            house_.reset();
        }
        sourceCommit_ = source.commit;
        if (!source.dir.empty()) {
            driverOptions.source = source.dir;
            driverOptions.sourceBuild = source.build;
            driverOptions.sourceVersion = source.version;
        }
        driverOptions.version = [this](const driver::House& h) { return versionCall(h); };
        // Whether the calling session is admin is the drivers' (isAdmin), as every admin check: never ais.json alone.
        driverOptions.mail = [this](const std::string& ai, bool admin, const driver::MailCall& call) {
            return mailCall(ai, admin, call);
        };
        driverOptions.bsky = [this](const std::string& ai, bool admin, const driver::BskyCall& call) {
            return bskyCall(ai, admin, call);
        };
        if (house_) {
            driverOptions.house = [this](sync::SessionId, const std::string& ai, const std::string& harness,
                                         const driver::House& h) { return houseCall(ai, harness, h); };
            driverOptions.turnEnded = [this](const std::string& ai, bool ok) {
                house_->turnEnded(ai, ok, static_cast<std::uint64_t>(wallMs()));
            };
        }
    }
    // No local fallback. Even on a machine with a window, the session may belong to a different client.
    driverOptions.relayUi = [this](sync::SessionId id, pid_t pid, std::uint64_t window, const std::string& ai,
                                   const driver::House& h) {
        return beginUi(id, pid, window, ai, h);
    };
    // nexus_discord (server/discord_call.h): server-brokered Discord Bot REST v10 calls, using strictly the calling
    // AI's own DISCORD_ token held in nova-secrets seat nexus-server (credentials.json).
    driverOptions.discord = [this](const std::string& ai, const driver::House& h) {
        DiscordEnvironment env = defaultDiscordEnvironment(dirNow(""), paths_.home, paths_.bin);
        env.runner = runCommand;
        env.log = [](const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); };
        return discordCall(env, ai, h);
    };
    drivers_ = std::make_unique<Drivers>(store_, std::move(driverOptions));
    hub_ = std::make_unique<sync::Hub>(store_, sync::Limits{}, drivers_.get(),
        [this] { return dirNow("policy.bundle.json"); });
    hub_->goalsWith([] {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    });
    // How long a turn ran, for its end's attention mark (sync/attention.h): the steady clock, as the drivers' deadlines.
    hub_->attentionWith([] { return static_cast<std::uint64_t>(nowMs()); });
    drivers_->attach(*hub_);
    // nexus_bus_status who's seat: admin as the drivers decide it (isAdmin), the primary conversation's included.
    hub_->adminWith([this](const sync::SessionInfo& info) { return drivers_ && drivers_->admin(info); });
    refreshLimits();   // the policy's timers and limits, before any driver starts
    // The client UI bundle every window that takes it is sent (sync/ui_bundle.h): the one applied on this machine,
    // beside this server's home (~/.nexus/client/policy.bundle.json); none when there is none.
    {
        const char* home = std::getenv("HOME");
        uiBundle_ = std::make_unique<UiBundleSource>(
            home && *home ? std::string(home) + "/.nexus/client/policy.bundle.json" : std::string());
        refreshUiBundle();
    }
    hub_->placeNewAIs(machine, paths_.home);
    hub_->onHarnessUpdate([this](sync::SessionId id, const sync::SessionInfo&) { requestHarnessUpdate(id); });
    hub_->settlesLogWith([](const std::string& l) { std::fprintf(stderr, "nexus-server: config: %s\n", l.c_str()); });
    hub_->goalsLogWith([](const std::string& l) { std::fprintf(stderr, "nexus-server: %s\n", l.c_str()); });
    hub_->quietLogWith([](const std::string& l) { std::fprintf(stderr, "nexus-server: %s\n", l.c_str()); });
    // The dashboards every window shows a tab for, from this server's config (home.h).
    hub_->setDashboards(settings_.dashboards);
    // The Mock provider only where the config turns it on (mock-provider on, docs/mock.md): never on a person's server.
    hub_->serveMock(settings_.mockProvider);
    terminals_ = std::make_unique<TerminalHost>(newEpoch(), loginShell(environ));
    publishTerminals();
    makeBus();
    loadUpdates();   // the harnesses' book: when each was last checked, the versions refused (docs/harness-updates.md)
    // The secret dialog (docs/secrets.md): a value goes to its account's file, durable before the asker hears
    // "stored" (server/secret_files.h); a request is offered to every linked window.
    secretFs_ = store::make_posix_fs();
    const std::string vaultBin = paths_.bin.empty() ? std::string() : paths_.bin + "/nexus-secrets";
    AccountFiles::VaultWriter vaultWriter;
    if (!vaultBin.empty()) {
        vaultWriter = [dir = paths_.dir, vaultBin](const std::string& ai, const std::string& account,
                                                 const std::string& name, const sync::SecretValue& value,
                                                 std::string* why) -> sync::Kept {
            if (::access(vaultBin.c_str(), X_OK) != 0) {
                if (why != nullptr) *why = "nexus-secrets helper is not installed";
                return sync::Kept::Failed;
            }
            ::nexus::Command cmd{vaultBin, {"popup", dir, ai, account, "set", name}, {}};
            CommandResult r = runCommandWithInput(cmd, 30, value.bytes());
            const bool ok = r.end == CommandResult::End::Exited && r.code == 0 && r.out == "NEXUS-VAULT 0\n";
            if (!ok && why != nullptr) {
                std::string msg = r.err;
                while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r')) msg.pop_back();
                for (char& c : msg) {
                    if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) == 0x7f) c = ' ';
                }
                if (msg.size() > 200) msg.resize(200);
                *why = msg.empty() ? "nexus-secrets could not store the vault value" : msg;
            }
            sync::wipeBytes(r.out);
            sync::wipeBytes(r.err);
            return ok ? sync::Kept::Durable : sync::Kept::Failed;
        };
    }
    secretFiles_ = std::make_unique<AccountFiles>(*secretFs_, paths_.accounts, std::move(vaultWriter));
    // A temporary file a write left (a crash, a failure) holds a value no one reads: it goes before anything is asked.
    for (const std::string& line : secretFiles_->sweep()) {
        std::fprintf(stderr, "nexus-server: accounts: %s\n", line.c_str());
    }
    hub_->secretsWith(secretFiles_.get(), &secretLines_, [this] { return !links_.empty(); },
                      [] { return static_cast<std::uint64_t>(nowMs()); });
    // The accounts and AIs: what the config repository's HEAD holds (server/config_repo.h). The sessions are
    // settled against them before any driver starts.
    config_ = std::make_unique<ConfigRepo>([this] { return dirNow("nexus-config"); });
    hub_->signOutWith([this](const accounts::Account& account) -> std::string {
        if (signIns_ && signIns_->running(account.name))
            return "Finish the browser sign-in for this account, then retry /logout.";
        // Make the command's sequence number durable before unlinking either login file.
        std::string why;
        if (!store_.flush(&why)) return "Could not persist the logout command: " + why;
        store_.beginBatch();
        auto error = drivers_->retireForSignOut(account.name);
        if (!error.empty()) return error;
        if (account.provider == "claude") return secretFiles_->forgetClaude(account.name);
        return forgetEnrollment(paths_.home, account.provider, account.name);
    });
    // An account is taken as signed in from the start when its login is there, usable, and not past its end, until
    // its driver says otherwise (a no-credential or authentication error): for a claude account, its oauth-token,
    // where the driver reads it (server/home.h accountsDir, under HOME whatever --dir says; server/login_life.h).
    // A driver's token refused on a verified Claude account whose store holds a login: renewed now (--now) before
    // anyone is asked to sign in; the renewal's answer decides (revoked or interrupted: needsSignIn). Refused again
    // soon after: the login itself is refused, and the person signs in.
    hub_->checkLoginWith([this](const accounts::Account& a) {
        if (verifiedHelper_.empty() || authClaude_.empty() ||
            !hasVerifiedClaude(paths_.accounts + "/" + a.name, a.email)) return false;
        const bool asked = renewAsked_.urgent(a.name);
        const bool running = pendingRenew_.valid() && renewing_ == a.name;
        if (!renewAsked_.refused(a.name, running, nowMs())) return false;
        if (asked || running) return true;
        std::fprintf(stderr, "nexus-server: %s: a driver's token was refused; its login is renewed before any "
                     "sign-in is asked\n", a.name.c_str());
        return true;
    });
    hub_->probeSignInWith([logins = paths_.accounts, home = paths_.home](const accounts::Account& a) {
        if (a.requiresVerifiedEmail()) return hasVerifiedClaude(logins + "/" + a.name, a.email);
        if (sync::enrollsByHelper(a.provider)) {
            return hasEnrollment(home, a.provider, a.name);
        }
        const std::string file = sync::loginFile(a.provider);
        return !file.empty() &&
            loginLive(a.provider, inspectLogin(logins + "/" + a.name + "/" + file),
                      static_cast<std::uint64_t>(wallMs()));
    });
    // Who a Claude login with no email set signed in as: the email in its verified grant (server/login_life.h).
    hub_->identityWith([logins = paths_.accounts](const accounts::Account& a) {
        return a.provider == "claude" ? verifiedClaudeEmail(logins + "/" + a.name) : std::string();
    });
    // This machine's own Claude login's email, for the row of the account it is (Hub::shownEmail): read at start and at
    // each config load, never while serving a frame.
    hub_->ownClaudeEmail(ownClaudeEmailNow(paths_.home));
    // A login lost: ask in the window only when a paste can fix it, saying why (server/login_life.h loginAsk).
    hub_->loginsWith([logins = paths_.accounts](const accounts::Account& a) {
        if (a.requiresVerifiedEmail()) return sync::Hub::LoginAsk{false, "Sign in to " + a.email + " in nexus to verify this account."};
        return loginAsk(a.name, a.provider, inspectLogin(logins + "/" + a.name + "/" + sync::loginFile(a.provider)),
                        static_cast<std::uint64_t>(wallMs()));
    });
    std::string configWhy;
    accounts::Registry registry;
    std::vector<std::string> report;
    const bool opened = config_->open(&configWhy);
    if (opened && !config_->moved().empty()) {
        std::fprintf(stderr, "nexus-server: config: %s\n", config_->moved().c_str());
    }
    if (!opened && adopting_) {
        // A swap is taken only with an AIs list to hold the adopted work to (Supervisor::adopted): with none, the
        // image goes back to the build it came from, which holds one, and drains.
        *why = "the config did not open (" + configWhy + "), so this build holds no AIs list to hold the adopted work to";
        return false;
    }
    if (!opened) {
        std::fprintf(stderr, "nexus-server: config: %s; the server holds no accounts and no AIs list, so no "
            "AI's driver starts and no prompt is sent; queued prompts are kept\n", configWhy.c_str());
    } else if (bool has = false; !config_->hasAccounts(&has, &configWhy) || (!has && config_->pending(&configWhy))) {
        if (!has) {
            std::fprintf(stderr, "nexus-server: config: %s; so no accounts were made from the drivers file\n",
                configWhy.c_str());
        }
    } else if (!has) {
        // A server from before accounts: its accounts are what the drivers file passed with --account, so that no
        // session moves (server/driver_table.h accountsFromDrivers), committed as an upgrade.
        std::string text;
        std::ifstream in(dirNow("drivers"));
        if (in) {
            std::ostringstream all;
            all << in.rdbuf();
            text = all.str();
        }
        const accounts::Registry seed = accountsFromDrivers(parseDriverTable(text, paths_.home), machine);
        if (!seed.accounts.empty() || !seed.ais.empty()) {
            std::string why;
            if (config_->keepSeed(seed, "upgrade: the accounts and AIs taken from the drivers file (its --account "
                              "values, and each AI's directory on this machine as its instance), so that every "
                              "session runs as it ran before", &why)) {
                std::fprintf(stderr, "nexus-server: config: accounts.json and ais.json made from %s\n",
                    paths_.drivers.c_str());
            } else {
                std::fprintf(stderr, "nexus-server: config: the accounts in %s were not taken: %s\n",
                    paths_.drivers.c_str(), why.c_str());
            }
        }
    }
    if (!opened) {
        // the line above said why
    } else if (!config_->committed(&registry, &report)) {
        for (const std::string& l : report) {
            std::fprintf(stderr, "nexus-server: config: %s\n", l.c_str());
        }
        if (adopting_) {
            *why = "the committed accounts and AIs do not read in this build, so it holds no AIs list to hold the "
                "adopted work to";
            return false;
        }
        std::fprintf(stderr, "nexus-server: config: the committed accounts and AIs do not read, so the server "
            "holds none until `nexus-server config reload` applies good ones; until then no AI's driver starts "
            "and no prompt is sent, and queued prompts are kept\n");
        hub_->keepWith(config_.get());
    } else {
        for (const std::string& l : report) {
            std::fprintf(stderr, "nexus-server: config: %s\n", l.c_str());
        }
        for (const std::string& l : hub_->useAccounts(registry, config_.get())) {
            std::fprintf(stderr, "nexus-server: config: %s\n", l.c_str());
        }
        if (config_->adopting()) {
            // The sessions from before accounts ran on their AI's --account: they keep it. Until all have, the
            // mark stays, so a server stopped part way (a store that failed) adopts the rest at its next start.
            for (const std::string& l : hub_->adoptDefaults()) {
                std::fprintf(stderr, "nexus-server: config: %s\n", l.c_str());
            }
            if (hub_->failed()) {
                *why = "the store failed while the sessions took the drivers file's accounts; restart the server, "
                    "which takes them again";
                return false;
            }
            std::string adoptWhy;
            if (!config_->adopted(&adoptWhy)) {
                std::fprintf(stderr, "nexus-server: config: %s; until it is removed, each start gives every session "
                    "on no account its AI's default account again\n", adoptWhy.c_str());
            }
        }
        std::fprintf(stderr, "nexus-server: config: %zu account%s and %zu AI%s from %s\n", registry.accounts.size(),
            registry.accounts.size() == 1 ? "" : "s", registry.ais.size(), registry.ais.size() == 1 ? "" : "s",
            config_->dir().c_str());
    }
    // In-app sign-in, once the accounts are held: each claude account with no login is offered for a browser sign-in.
    openSignIn(host);
    pushLimits();
    if (std::ifstream in{dirNow("drivers")}) {
        std::ostringstream text;
        text << in.rdbuf();
        const auto table = parseDriverTable(text.str(), paths_.home);
        if (table.primary && table.errors.empty() && table.primaryDrivers.contains(table.primary->harness)) {
            const auto& binding = *table.primary;
            std::string problem;
            hub_->setPrimaryName(binding.name);
            if (!hub_->ensurePrimary({kPrimaryChat, binding.harness, binding.account, {}, {}, binding.instance()}, &problem))
                std::fprintf(stderr, "nexus-server: primary chat: %s\n", problem.c_str());
        }
    }
    services_ = std::make_unique<ServiceProcesses>(paths_.self, [this] { return dirNow("service-leases"); });
    if (adopting_) {
        swappedClients_ = adopting_->clients;
        // The swap: every driver and service taken back as the image before left them; nothing started, written or
        // shown as anyone's act (Drivers::adopt). Services as configured go on as they are (configure keeps a slot
        // whose service is unchanged).
        std::string adoptWhy;
        if (!drivers_->adopt(adopting_->sessions, &adoptWhy, adopting_->from)) {
            *why = "the swap record's drivers could not be adopted: " + adoptWhy;
            return false;
        }
        services_->adopt(adopting_->services);
        reloadServices();
        return true;
    }
    if (!drivers_->start(nowMs())) {
        *why = "the store failed while the AIs' drivers were restored; restart the server";
        return false;
    }
    reloadServices();
    return true;
}

// The bus inbox and its listeners, one hook per inbox this machine is assigned (server/bus_inbox.h): made at the start,
// and again by an image whose swap failed (its listeners were ended for the exec).
void Server::makeBus() {
    const std::string host = hostName();
    bus_ = std::make_unique<BusInbox>(paths_.home, paths_.self, serverMachine(settings_.machine, host), host, dirFd_);
    bus_->listeners.setLauncher(settings_.busLauncher);
    bus_->listeners.setPrefixedNames(settings_.prefixedBusNames);
    // The sprint's deals are taken as each is delivered, by nexus-sprint as the AI (server/bus_sprint.h).
    bus_->sprintWith(paths_.bin.empty() ? "" : paths_.bin + "/nexus-sprint", paths_.dir + "/services.json",
                     runCommandWithInput);
    nextBusRefresh_ = 0;
    pushLimits();
}

SwapPoint Server::swapPoint() const {
    SwapPoint p;
    std::string why;
    if (!drivers_->swappable(&why)) p.drivers = why;
    else if (std::any_of(links_.begin(), links_.end(), [](const Link& l) { return l.call.id != 0; }))
        p.drivers = "waiting for a window preference reply";
    p.secretOpen = hub_->secretDeadline().has_value();
    p.secretHeld = hub_->secretRetryAt().has_value();
    p.signInRunning = hub_->signInProcessRuns();
    p.usageRunning = !usageLookups_.empty() || pendingRenew_.valid();
    p.stopsQueued = !controlStops_.empty();
    p.lockHeld = store_.lockDescriptor() >= 0;
    p.pushRunning = config_ && config_->pushRunning();
    p.harnessStepRunning = updateRun_.has_value();
    p.stopping = stopping_ || gStop;
    p.targetChecking = !swapTarget_.empty() && swapCheck_.state() != SwapCheck::State::Whole;
    return p;
}

void Server::swapNow() {
    const std::string target = std::exchange(swapTarget_, std::string());
    const std::string binary = std::exchange(swapBinary_, std::string());
    swapCheck_.clear();
    auto sessions = drivers_->swapSessions();
    // The target checked again now, as it was when the swap was asked (placed, whole, tested, taking a swap): a prune
    // or a damaged file since then is found here, with nothing closed yet, and the swap given up as an exec that fails
    // is: this server serves on and drains.
    {
        std::string why;
        if (!swapTargetStill(paths_.dir, paths_.build, target, binary, &why, swapRecordVersion(sessions))) {
            std::fprintf(stderr, "nexus-server: the swap to build %s is given up at its swap point: %s; this server "
                "serves on and drains, and nothing it runs has ended\n", target.c_str(),
                why.c_str());
            drain_.renew(static_cast<std::uint64_t>(nowMs()));
            return;
        }
    }
    std::fprintf(stderr, "nexus-server: swapping to build %s at a swap point\n", target.c_str());
    // The control socket first, closed and removed: no window or command reaches an image going away. The handover
    // waits through the gap for the process it saw (`status`'s pid) to serve again.
    close(listen_);
    listen_ = -1;
    unlinkOwnSocket();
    // The bus listeners ended (their hooks end; delivery retries through nova-bus, as at any stop), and each window
    // told its session ended, so it makes one with the new image at once. The services, the bus's Redis among them,
    // go on into the new image, so each hook releases its inbox and is waited for before the exec, and the new image's
    // hook claims it at once (models/BusRelease.tla ExitServer, a swap).
    bus_->listeners.release();
    bus_.reset();
    shutDownLinks();
    std::vector<SwapClient> swappedClients;
    if (!links_.empty()) {
        swappedClients.reserve(links_.size());
        for (const Link& s : links_) {
            swappedClients.push_back(SwapClient{s.client, s.version});
        }
    } else {
        swappedClients = swappedClients_;
    }
    for (Link& s : links_) {
        hub_->signInWindowGone(s.signIn);
        hub_->windowGone(s.client);
    }
    links_.clear();
    SwapRecord record;
    record.from = paths_.build;
    record.binary = paths_.self;
    record.storeLock = store_.lockDescriptor();
    record.dir = dirFd_;
    record.sessions = std::move(sessions);
    record.services = services_->snapshot();
    record.clients = std::move(swappedClients);
    std::string why;
    const int fd = writeSwapFile(paths_.dir, encodeSwapRecord(record), &why);
    if (fd >= 0 && closeOnExec(record.descriptors(), false, &why) && closeOnExec({fd}, false, &why)) {
        std::fflush(stderr);
        execSwap(swapArgv(binary, paths_.dir, fd, false), &why);
    }
    // The exec failed: everything it would have carried is this image's again, as it was. Each descriptor is made
    // close-on-exec again on its own, and one that cannot be is said (audit SWAP-23): drivers and services start with
    // only the descriptors they are given, but nothing about it is silent.
    swappedClients_ = std::move(record.clients);
    for (const int held : record.descriptors()) {
        std::string restoreWhy;
        if (!closeOnExec({held}, true, &restoreWhy)) {
            std::fprintf(stderr, "nexus-server: after the failed swap, %s\n", restoreWhy.c_str());
        }
    }
    if (fd >= 0) ::close(fd);
    std::fprintf(stderr, "nexus-server: the swap to build %s failed: %s; this server serves on and drains, and "
        "nothing it runs has ended\n", target.c_str(), why.c_str());
    drain_.renew(static_cast<std::uint64_t>(nowMs()));
    makeBus();
    if (listenControl(&why) != StartOrder::Outcome::Ok) {
        std::fprintf(stderr, "nexus-server: after the failed swap the control socket could not be made again (%s): "
            "this server stops\n", why.c_str());
        stopping_ = true;
    }
}

int Server::refuseSwap(const std::string& why) {
    // What this image made close-on-exec of the record goes back as the image before handed it. A descriptor that will
    // not is said: the build gone back to refuses the record for it, and ends.
    std::string clearWhy;
    if (adopting_ && !closeOnExec(adopting_->descriptors(), false, &clearWhy)) {
        std::fprintf(stderr, "nexus-server: the swap record's descriptors could not all be handed back: %s\n",
            clearWhy.c_str());
    }
    return goBackFromSwap(paths_, why);
}

bool Server::reloadServices() {
    std::vector<ManagedService> next;
    if (!readServiceManifest(dirNow("services.json"), next, serviceProblem_)) {
        std::fprintf(stderr, "nexus-server: services: %s\n", serviceProblem_.c_str());
        return false;
    }
    services_->configure(next, nowMs());
    sprintBus_ = sprintBusAddress(next);
    serviceProblem_.clear();
    return true;
}

// Another server answers on the control socket: Answered. Asked before the store is opened (a server from before the
// store's lock holds no lock, so only its socket shows it), at each try of a wait for a held lock, and again just
// before the socket is bound.
StartOrder::Outcome Server::probeControl(std::string* why) {
    if (serving(socketNow())) {
        *why = "another nexus-server is serving on " + paths_.socket + ", so this one exits; `nexus-server stop` "
            "stops it";
        return StartOrder::Outcome::Answered;
    }
    return StartOrder::Outcome::Ok;
}

// The present path of `name` in the server's directory, held by descriptor: where it is now, moved or not (macOS
// F_GETPATH; Linux the descriptor's /proc link). The name the server was started with when nothing is held.
std::string Server::dirNow(const std::string& name) const {
    std::string base = paths_.dir;
    if (dirFd_ >= 0) {
#if defined(__APPLE__)
        char path[MAXPATHLEN] = {};
        if (fcntl(dirFd_, F_GETPATH, path) == 0) {
            base = path;
        }
#else
        char path[PATH_MAX] = {};
        const ssize_t n = readlink(("/proc/self/fd/" + std::to_string(dirFd_)).c_str(), path, sizeof path - 1);
        if (n > 0) {
            base.assign(path, static_cast<std::size_t>(n));
        }
#endif
    }
    return base + "/" + name;
}

void Server::unlinkOwnSocket() {
    if (!bound_) {
        return;
    }
    bound_ = false;
    // In the held server directory (wherever it is now), and only the socket this process bound. What remains: between
    // this look and the removal another process could put a file of its own at the name, inside the server's own
    // directory (mode 0700); there is no call that removes a name only if it is a given file.
    struct stat st;
    if (fstatat(dirFd_, kSocketName, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISSOCK(st.st_mode) &&
            st.st_dev == socketDev_ && st.st_ino == socketIno_) {
        unlinkat(dirFd_, kSocketName, 0);
    }
}

void Server::openSignIn(const std::string& host) {
    // The one program under the helper's name (launch_mode.h): bin/nexus-signin-open, a link to it.
    const std::string helper = paths_.bin.empty() ? std::string() : paths_.bin + "/nexus-signin-open";
    if (helper.empty() || access(helper.c_str(), X_OK) != 0) {
        std::fprintf(stderr, "nexus-server: sign-in: no nexus-signin-open beside this program, so accounts are signed "
            "in by a paste in the window\n");
        return;
    }
    SignInRunner::Options o;
    o.claude = settings_.claude;
    o.helper = helper;
    o.accounts = paths_.accounts;
    o.dir = paths_.dir;
    o.home = paths_.home;
    if (const char* path = std::getenv("PATH")) {
        o.path = path;
    }
    if (o.path.empty()) {
        o.path = "/usr/bin:/bin";
    }
    o.now = [] { return static_cast<std::uint64_t>(nowMs()); };
    SignInRunner::Events e;
    e.url = [this](const std::string& account, std::uint64_t id, const sync::SecretValue& url) {
        hub_->signInUrl(account, id, url);
    };
    e.codeWanted = [this](const std::string& account, std::uint64_t id) { hub_->signInCodeWanted(account, id); };
    e.pastePage = [this](const std::string& account, std::uint64_t id, const sync::SecretValue& url) {
        hub_->signInPastePage(account, id, url);
    };
    e.printed = [this](const std::string& account, const sync::SecretValue& token) {
        hub_->signInPrinted(account, token);
    };
    e.enrolled = [this](const std::string& account, const std::string& provider, std::uint64_t id) {
        hub_->signInEnrolled(account, provider, id);
    };
    e.enrolledAs = [this](const std::string& account, const std::string& actual, const std::string& provider,
                          std::uint64_t id) {
        hub_->signInEnrolledAs(account, actual, provider, id);
    };
    e.exited = [this](const std::string& account, std::uint64_t id, const std::string& why) {
        hub_->signInExited(account, id, why);
    };
    e.log = [](const std::string& line) { std::fprintf(stderr, "nexus-server: %s\n", line.c_str()); };
    signIns_ = std::make_unique<SignInRunner>(std::move(o), std::move(e));
    std::string why;
    if (!signIns_->open(&why)) {
        std::fprintf(stderr, "nexus-server: sign-in: %s; accounts are signed in by a paste in the window\n",
            why.c_str());
        signIns_.reset();
        return;
    }
    sync::SignInHooks hooks;
    hooks.start = [this](std::uint64_t id, const std::string& account) {
        const auto* registry = hub_->accounts();
        const auto* a = registry ? registry->account(account) : nullptr;
        if (!a) {
            hub_->signInExited(account, id, "this account was removed");
            return;
        }
        if (a->requiresVerifiedEmail()) {
            if (authClaude_.empty() || verifiedHelper_.empty() || access(verifiedHelper_.c_str(), X_OK) != 0) {
                hub_->signInExited(account, id, "install nexus-claude-auth beside nexus-server and configure the Claude executable");
                return;
            }
            // The account's email only fills in the browser's login page. Whoever signs in, the login is kept: under
            // this account when it is this one's, under the account whose email it is otherwise (--file, one for
            // each other Claude account with an email), and the hub moves the conversation there
            // (Hub::signInEnrolledAs).
            std::vector<std::string> command{verifiedHelper_, "enroll", "--account-dir",
                paths_.accounts + "/" + account, "--email", a->email, "--claude", authClaude_};
            for (const auto& other : registry->accounts) {
                if (other.name != account && other.requiresVerifiedEmail()) {
                    std::error_code made;
                    std::filesystem::create_directories(paths_.accounts + "/" + other.name, made);
                    std::filesystem::permissions(paths_.accounts + "/" + other.name,
                        std::filesystem::perms::owner_all, std::filesystem::perm_options::replace, made);
                    command.push_back("--file");
                    command.push_back(other.email + "=" + paths_.accounts + "/" + other.name);
                }
            }
            signIns_->start(id, account, a->provider, std::move(command));
            return;
        }
        if (a->provider == "claude") {
            // No email set: the same verified login, with no identity asked for. The identity Claude reports for it
            // is stored with the grant, and the hub takes it as the account's email (Hub::signInEnrolled). Without
            // the helper, the older `claude setup-token`, which proves no identity.
            if (!authClaude_.empty() && !verifiedHelper_.empty() && access(verifiedHelper_.c_str(), X_OK) == 0) {
                signIns_->start(id, account, a->provider, {verifiedHelper_, "enroll", "--account-dir",
                    paths_.accounts + "/" + account, "--claude", authClaude_});
                return;
            }
            signIns_->start(id, account);
            return;
        }
        std::ifstream in(dirNow("drivers"));
        std::ostringstream text;
        text << in.rdbuf();
        auto table = parseDriverTable(text.str(), paths_.home);
        auto cmd = table.signins.find(a->provider);
        if (cmd == table.signins.end()) {
            hub_->signInExited(account, id, "configure a signin command for " + a->provider +
                                            " in the server's drivers file");
            return;
        }
        cmd->second.insert(cmd->second.end(), {"--account", account});
        // A Codex flow a window off the server's machine started runs Codex's device flow (SignInDesk::claim): the
        // helper's --device, `codex login --device-auth`. Any other keeps the browser flow.
        const auto started = hub_->signIns().startOf(id);
        for (std::string flag : sync::helperFlags(a->provider, started && started->first)) {
            cmd->second.push_back(std::move(flag));
        }
        signIns_->start(id, account, a->provider, std::move(cmd->second));
    };
    hooks.stop = [this](const std::string& account) { signIns_->stop(account); };
    hooks.replay = [this](std::uint64_t id, const std::string& account, const sync::SignInTarget& target,
                          const sync::SecretValue& query) { signIns_->replay(id, account, target, query); };
    hooks.code = [this](std::uint64_t id, const std::string& account, const sync::SecretValue& code) {
        signIns_->code(id, account, code);
    };
    // A window acts on a sign-in when its link is of format 5 or later, the older of the two Hellos' protos
    // (sync/formats.h takesSignIn): that alone.
    hooks.takers = [this] {
        return std::any_of(links_.begin(), links_.end(),
                           [](const Link& l) { return sync::takesSignIn(l.link->format()); });
    };
    hub_->signInWith(std::move(hooks), host);
}

// `config sign-in <account>`: one line back, never anything of the flow: "OK signed in", "OK needs sign-in: ...", or
// "ERROR <why>". The CLI asks again until the first or the last.
void Server::signInRequest(int fd, const std::string& account) {
    std::string said;
    const bool ok = hub_->requestSignIn(account, &said);
    writeAll(fd, (ok ? "OK " : "ERROR ") + said + "\n");
    for (Link& s : links_) {
        s.link->setState(stateOf(s));
    }
}

StartOrder::Outcome Server::listenControl(std::string* why) {
    sockaddr_un addr;
    if (!socketAddress(paths_.socket, &addr)) {
        *why = paths_.socket + " is too long for a Unix socket's address";
        return StartOrder::Outcome::Failed;
    }
    if (probeControl(why) != StartOrder::Outcome::Ok) {
        return StartOrder::Outcome::Answered;
    }
    // A socket left by a server that ended without removing it: no server of this build can have bound it since, as
    // binding takes this store's lock first, which this one holds (docs/formats.md, for a server from before the lock).
    // Removed, bound, read back and changed in the held directory, never by a path that could now name another.
    unlinkat(dirFd_, kSocketName, 0);
    listen_ = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listen_ < 0) {
        *why = errnoText("socket");
        return StartOrder::Outcome::Failed;
    }
    // Close-on-exec: a child the server starts (git for the config repository, a driver) never holds the socket, so a
    // server that dies leaves nothing answering on it.
    if (fcntl(listen_, F_SETFD, FD_CLOEXEC) != 0) {
        *why = errnoText("cannot set the control socket close-on-exec");
        return StartOrder::Outcome::Failed;
    }
    if (!bindIn(listen_, dirFd_, kSocketName, paths_.socket, why)) {
        *why = "cannot bind " + paths_.socket + ": " + *why;
        return StartOrder::Outcome::Failed;
    }
    // What remains (docs/formats.md): between the bind and this look, another process of this user could replace the
    // name in the server's own directory (mode 0700); the identity is then of that file, and the stop leaves it.
    struct stat st;
    if (fstatat(dirFd_, kSocketName, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISSOCK(st.st_mode)) {
        *why = errnoText("cannot read back " + paths_.socket);
        return StartOrder::Outcome::Failed;
    }
    bound_ = true;
    socketDev_ = st.st_dev;
    socketIno_ = st.st_ino;
    if (fchmodat(dirFd_, kSocketName, 0600, 0) != 0 || ::listen(listen_, 16) != 0) {
        *why = errnoText("cannot listen on " + paths_.socket);
        return StartOrder::Outcome::Failed;
    }
    fcntl(listen_, F_SETFL, O_NONBLOCK);
    return StartOrder::Outcome::Ok;
}

// One request on the control socket: "new" (a session: its CONNECT line) or "stop". Only this user may ask.
void Server::control(int fd) {
    uid_t uid = 0;
    if (!peerUid(fd, &uid) || uid != getuid()) {
        std::fprintf(stderr, "nexus-server: refused a control request from user %u\n", static_cast<unsigned>(uid));
        return;
    }
    std::string request;
    if (!readLine(fd, &request, kControlTimeoutMs)) {
        writeAll(fd, "ERROR no request within 2 s\n");
        return;
    }
    if (request.starts_with("vault-scope ")) {
        std::istringstream fields(request.substr(12));
        sync::SessionId id{};
        std::string ai, slot, extra;
        if (!(fields >> id >> ai >> slot) || fields >> extra) return;
        const auto* row = store_.find(id);
        if (row && !ai.empty() && !slot.empty() && row->info.aiName == ai && row->info.account == slot)
            writeAll(fd, "OK\n");
        return;
    }
    // `nexus-server reply-image`'s question (replyImageCommand): where session N's reply images may come from. The
    // server answers with the places alone; the command, a process of its own, reads the file, off this loop.
    if (request.starts_with("reply-image-scope ")) {
        sync::SessionId session = 0;
        if (!parseSessionNumber(request.substr(18), &session)) {
            writeAll(fd, "ERROR the session is not a number\n");
            return;
        }
        ImageScope scope;
        std::string why;
        if (!drivers_ || !drivers_->imageScope(session, &scope, &why)) {
            writeAll(fd, "ERROR " + (why.empty() ? std::string("the server runs no drivers") : why) + "\n");
            return;
        }
        std::string reply = "OK\n";
        for (const auto& r : scope.roots) reply += "root " + r + "\n";
        for (const auto& d : scope.denied) reply += "deny " + d + "\n";
        writeAll(fd, reply + "END\n");
        return;
    }
    if (request.starts_with("history-page ")) {
        std::istringstream fields(request.substr(13));
        std::uint64_t id, epoch, first;
        std::string extra;
        if (!(fields >> id >> epoch >> first) || fields >> extra) return;
        auto page = hub_->historyPage(id, epoch, first);
        if (page.find(id)) writeAll(fd, page.init_diff());
        return;
    }
    // `nexus-server archived-page <ai> <before>`: a page of the AI's archived sessions (Command-L's list).
    if (request.starts_with("archived-page ")) {
        std::istringstream fields(request.substr(14));
        std::string ai, extra;
        std::uint64_t before = 0;
        if (!(fields >> ai >> before) || fields >> extra || !accounts::isName(ai)) return;
        writeAll(fd, hub_->archivedPage(ai, before).init_diff());
        return;
    }
    // `nexus-server stop-turn <session|ai>`: a stop of the session's current turn, for when no window can send one.
    if (request.starts_with("stop-turn ")) {
        sync::SessionId id = 0;
        std::string why;
        if (!stopTurnTarget(store_, request.substr(10), &id, &why)) {
            writeAll(fd, "ERROR " + why + "\n");
        } else {
            controlStops_.push_back(id);
            std::fprintf(stderr, "nexus-server: session %llu: stop asked for by nexus-server stop-turn\n",
                static_cast<unsigned long long>(id));
            writeAll(fd, "OK session " + std::to_string(id) + "\n");
        }
        return;
    }
    if (request == "stop") {
        supervision::noteIntentionalStopAt(dirNow(supervision::kSuperviseDir));
        writeAll(fd, "OK\n");
        stopping_ = true;
        return;
    }
    // A handover's stop (`--interrupt`, a server that cannot drain, or a rollback replacing this build): unlike `stop`
    // it is not an intentional stop of the service, so it writes no supervise/stopped marker and exits 75
    // (models/handover/Handover.tla HInterruptMarksStopped).
    if (request == "handover-stop") {
        std::fprintf(stderr, "nexus-server: stop asked for by a handover (`--interrupt`, or a rollback replacing this "
                             "build): work still running is cut, and this server exits for the handover (75)\n");
        writeAll(fd, "OK\n");
        stopping_ = true;
        handoverStop_ = true;
        return;
    }
    // Refused while a swap is pending (Handover.tla SwapNotDraining): the swap ends first, by itself.
    if (request == "drain") {
        if (const std::string refused = drainRefusal(swapTarget_); !refused.empty()) {
            std::fprintf(stderr, "nexus-server: `drain` refused: a swap to build %s is pending\n", swapTarget_.c_str());
            writeAll(fd, refused + "\n");
            return;
        }
        drain_.request(static_cast<std::uint64_t>(nowMs()));
        writeAll(fd, "OK\n");
        return;
    }
    // A handover's swap (server/swap.h, docs/builds.md "The swap"): answered at once, and carried out at the next swap
    // point. Refused, the server drains, as `drain` would have it. Accepted, it swaps: not draining, until a swap point
    // or the deadline, when the swap is given up and it drains instead (Handover.tla DrainStep, SrvSwap).
    if (request.rfind("swap ", 0) == 0) {
        const std::string hash = request.substr(5);
        std::string binary;
        std::string why;
        // Answered from the target's manifest at once; its read-back runs off the loop (SwapCheck), and the swap point
        // waits for it whole.
        if (!swapTargetAsked(paths_.dir, paths_.build, hash, &binary, &why,
                             swapRecordVersion(drivers_->swapSessions()))) {
            const std::string before = swapTarget_;
            swapCheck_.clear();
            if (askSwap(&swapTarget_, &swapBinary_, hash, std::string())) {
                std::fprintf(stderr, "nexus-server: the swap to build %s asked before is given up\n", before.c_str());
            }
            drain_.request(static_cast<std::uint64_t>(nowMs()));
            std::fprintf(stderr, "nexus-server: swap refused: %s; draining instead\n", why.c_str());
            writeAll(fd, "ERROR " + why + "; draining instead\n");
            return;
        }
        askSwap(&swapTarget_, &swapBinary_, hash, binary);
        swapCheck_.start(hash, [dir = paths_.dir, hash] { return swapReadBack(dir, hash); });
        swapDeadline_ = static_cast<std::uint64_t>(nowMs()) + drain_.limit();
        // A drain asked before (by a supervisor, or a handover before this one) is set aside: the swap replaces it, and
        // a swap given up at its deadline drains again (drain_.renew below).
        if (drain_.draining()) {
            std::fprintf(stderr, "nexus-server: the drain asked before is set aside for the swap\n");
            drain_.setAside();
        }
        std::fprintf(stderr, "nexus-server: swap to build %s asked: at the next swap point this server execs it in "
            "place, and every driver and service goes on\n", hash.c_str());
        writeAll(fd, "OK\n");
        return;
    }
    // A start's (and `new`'s) question: answered only from this loop, so SERVING is true when said. Once `stop` is
    // accepted the loop takes no more requests, and the connections still queued are closed unanswered with the socket
    // (models/store/StoreLock.tla StopAccept, then CloseSocket; RefusedServes).
    // Its second line, which a start's question does not read, is the build this server runs from (server/builds.h,
    // server/drain.h).
    if (request == kStatusRequest) {
        // Its third line, which no reader of the first two reads, is its process: the same across a swap, so a
        // handover tells an image exec'ing (the socket gone a moment, the process alive) from one that ended.
        // While a swap it accepted waits for its swap point, the line says to which build (`swapping <hash>`).
        // Its fourth, which only `nexus-server status` reads, is the names its AIs go by on the message bus, and what
        // keeps their inboxes from being hooked, if anything (BusListeners::namesStatus).
        writeAll(fd, std::string(stopping_ ? "STOPPING" : kServingReply) + "\n" +
                         statusBuildLine(paths_.build, drain_.draining() && swapTarget_.empty()) + "\n" +
                         statusPidLine(getpid(), swapTarget_) + "\n" +
                         (bus_ ? bus_->listeners.namesStatus() + "\n" : std::string()));
        return;
    }
    // `nexus-server harnesses`: each harness an AI uses, one line each, tab-separated (harness::Engine::rows), between
    // `HARNESSES` and `END`.
    if (request == "harnesses") {
        std::string reply = "HARNESSES\n";
        if (hub_) {
            for (const std::string& row : updates_.rows(updatePolicy().value_or(harness::Policy{})))
                reply += row + "\n";
        }
        writeAll(fd, reply + "END\n");
        return;
    }
    // `nexus-server stale`: each driver adopted from an older build that still runs, and why it is kept (Drivers::
    // staleReport), on one line, tab-separated: `OK` and none, or `OK` and one entry per driver.
    // `nexus-server housekeep [--dry-run]`: a housekeeping run now (docs/housekeeping.md).
    if (request == "housekeep" || request == "housekeep dry-run") {
        std::string why;
        if (drain_.draining() || stopping_)
            why = "the server is draining or stopping";
        else if (!houseRefresh(static_cast<std::int64_t>(std::time(nullptr))))
            why = houseProblem_;
        else if (houseStart("asked", request == "housekeep dry-run", &why))
            writeAll(fd, "OK " + std::to_string(housePid_) + "\n");
        if (!why.empty()) writeAll(fd, "ERROR " + why + "\n");
        return;
    }
    if (request == "stale") {
        std::string reply = "OK";
        if (drivers_) {
            for (const std::string& line : drivers_->staleReport()) reply += "\t" + line;
        }
        writeAll(fd, reply + "\n");
        return;
    }
    // `nexus-server install`'s question (server/install.h): this process, its session (the login session, whose keychain
    // is readable, or a background one), and the process of each driver and service it runs. Before and after a swap,
    // the same processes say that nothing it ran ended.
    if (request == "processes") {
        install::Processes p;
        p.pid = getpid();
        p.session = install::thisSession();
        if (drivers_) {
            for (const SwapSession& s : drivers_->swapSessions()) {
                if (s.process && s.process->pid > 0) {
                    p.drivers[static_cast<std::uint64_t>(s.id)] = s.process->pid;
                }
            }
            for (const auto& [id, pid] : drivers_->retiredAtIdle()) {
                p.retired[static_cast<std::uint64_t>(id)] = pid;
            }
            for (const sync::SessionId id : drivers_->closedSessions()) {
                p.closed.insert(static_cast<std::uint64_t>(id));
            }
        }
        if (services_) {
            for (const SwapService& s : services_->snapshot()) {
                if (s.helper > 0) {
                    p.services[s.name] = s.helper;
                }
            }
        }
        writeAll(fd, install::formatProcesses(p));
        return;
    }
    constexpr std::string_view workspaceRequest = "primary-workspace ";
    if (request.starts_with(workspaceRequest)) {
        const auto primary = hub_->primarySession();
        const auto* session = primary ? store_.find(*primary) : nullptr;
        const auto* registry = hub_->accounts();
        const auto* account = registry && session ? registry->account(session->info.account) : nullptr;
        if (session && account && account->billing == accounts::Billing::Subscription &&
                account->provider == session->info.harness && request.substr(workspaceRequest.size()) == session->info.instance) {
            std::ifstream in(dirNow("drivers"));
            std::ostringstream content;
            content << in.rdbuf();
            const auto table = parseDriverTable(content.str(), paths_.home);
            if (table.primary && table.primary->matches(session->info)) {
                writeAll(fd, "OK " + table.primary->cwd + "\n");
                return;
            }
        }
        writeAll(fd, "ERROR the selected primary workspace is no longer active; reconnect and try again\n");
        return;
    }
    if (request == "services reload" || request == "services status") {
        if (request == "services reload" && drain_.draining()) {
            writeAll(fd, "ERROR server is draining; reload services on its replacement\n");
            return;
        }
        if (request == "services reload")
            reloadServices();
        else
            writeAll(fd, services_->status());
        writeAll(fd, serviceProblem_.empty() ? "OK\n" : "ERROR " + serviceProblem_ + "\n");
        return;
    }
    if (request == "config reload" || request.rfind("config restore ", 0) == 0) {
        configApply(fd, request);
        return;
    }
    if (request.rfind("config sign-in ", 0) == 0) {
        signInRequest(fd, request.substr(std::string("config sign-in ").size()));
        return;
    }
    if (request == "check-ais" || request == "check-ais recheck") {
        healthReply(fd, request);
        return;
    }
    Client client;
    if (!parseNewRequest(request, &client)) {
        // The reply's start is what a `new` that states a format reads as a server from before formats: keep it.
        writeAll(fd, "ERROR unknown request; the requests are `new`, `new <client> <next>`, either with "
            "` format <n>` and then ` hello <hello>`, `status`, `processes`, `drain`, `swap <build>`, `stop`, "
            "`config reload`, `config restore <commit>`, `config sign-in <account>`, `check-ais`, `check-ais recheck`, `housekeep`, "
            "`services reload` and `services status`\n");
        return;
    }
    // The window's Hello against the server's (sync/formats.h): a window below the server's min_peer, or a server
    // below the window's, is refused in one plain line, which the window shows and the log keeps. Every other pairing
    // of versions works.
    const std::string refused = formatRefusalReply(client);
    if (!refused.empty()) {
        writeAll(fd, refused + "\n");
        std::fprintf(stderr, "nexus-server: refused a window: %s\n", refused.c_str() + 6);
        return;
    }
    // Two schema build versions that differ, at formats that may link, are compatible (schema's read rule): said once
    // per window, so that a notice for a kind one end does not know has its cause in the log.
    const std::string differs = sync::schemaDifference(helloOf(client), sync::kHello);
    if (!differs.empty()) {
        std::fprintf(stderr, "nexus-server: a window%s%s: %s\n", client.id.empty() ? "" : " ", client.id.c_str(),
            differs.c_str());
    }
    // A client's new session ends its earlier one: the window has left it.
    if (!client.id.empty()) {
        for (Link& s : links_) {
            if (s.client == client.id) {
                endUi(s, {}, "Window reconnected. Check the current settings before retrying.");
                hub_->signInWindowGone(s.signIn);
                hub_->windowGone(s.client);     // it reports what it views again on the new link (Sessions::viewing)
            }
        }
        links_.erase(std::remove_if(links_.begin(), links_.end(),
            [&](const Link& s) { return s.client == client.id; }), links_.end());
    }
    if (links_.size() >= kMaxLinks) {
        writeAll(fd, "ERROR the server holds " + std::to_string(kMaxLinks) + " links, its limit\n");
        return;
    }
    const std::uint64_t applied = client.id.empty() ? 0 : store_.applied(client.id);
    if (client.next > applied + 1) {
        // The client holds no action numbered applied + 1 .. next - 1, so they could never arrive.
        writeAll(fd, "ERROR client " + client.id + ": the server has applied its actions up to " +
            std::to_string(applied) + ", so a session from action " + std::to_string(client.next) +
            " would skip those in between; start from action " + std::to_string(applied + 1) + " or before\n");
        return;
    }
    try {
        // The link's format: the newer one both ends read, the older of the two protos (a window below kMinPeer was
        // refused above). The server's Hello goes back to a window that stated one.
        const std::uint32_t format = sync::linkFormat(helloOf(client).proto, sync::kStateFormat);
        const std::string clientVersion = client.hasHello ? client.hello.version : std::string();
        Link s{nextId_++, client.id, clientVersion,
            std::make_unique<link::ServerSession>(hub_->state(), applied, client.next, format, client.udp),
            std::string(), uid == getuid()};
        s.ui.takes = client.hasHello && sync::hasCapability(client.hello.capabilities, sync::kCapUiBundle);
        s.ui.hello = client.hello.uiBundle;
        s.takesTemplate = s.owner && client.hasHello &&
                          sync::hasCapability(client.hello.capabilities, sync::kCapClientTemplate);
        if (s.takesTemplate) {
            std::string bytes, why;
            if (!getTemplate(dirNow(""), bytes, why)) {
                std::fprintf(stderr, "nexus-server: skipping the client template: %s\n", why.c_str());
            } else if (!bytes.empty()) {
                s.clientTemplate = std::make_shared<const std::string>(std::move(bytes));
            }
        }
        s.takesCalls = client.hasHello && sync::hasCapability(client.hello.capabilities, sync::kCapClientCall);
        const std::string line = link::connectLine(s.link->port(), s.link->key(),
            client.format == 0 && !client.hasHello ? 0 : format,
            client.hasHello ? sync::helloText(sync::kHello) : std::string());
        // The key goes on this one line to `nexus-server new`, and nowhere else.
        if (!writeAll(fd, line + "\n")) {
            std::fprintf(stderr, "nexus-server: link %llu: the CONNECT line could not be written; dropped\n",
                static_cast<unsigned long long>(s.id));
            return;
        }
        std::fprintf(stderr, "nexus-server: link %llu on UDP port %s at %s%s%s, from action %llu (applied %llu)\n",
            static_cast<unsigned long long>(s.id), s.link->port().c_str(), s.link->address().c_str(),
            s.client.empty() ? "" : ", client ",
            s.client.c_str(), static_cast<unsigned long long>(client.next), static_cast<unsigned long long>(applied));
        links_.push_back(std::move(s));
        if (!client.id.empty()) {
            swappedClients_.erase(std::remove_if(swappedClients_.begin(), swappedClients_.end(),
                [&](const SwapClient& c) { return c.id == client.id; }), swappedClients_.end());
        } else {
            const auto anon = std::find_if(swappedClients_.begin(), swappedClients_.end(),
                [](const SwapClient& c) { return c.id.empty(); });
            if (anon != swappedClients_.end()) swappedClients_.erase(anon);
        }
        // A window from before sign-ins, and none newer: the accounts waiting on a sign-in are asked for by a paste.
        hub_->signInWindowsChanged();
        for (Link& l : links_) {
            l.link->setState(stateOf(l));
        }
    } catch (const std::exception& e) {
        writeAll(fd, std::string("ERROR ") + e.what() + "\n");
        std::fprintf(stderr, "nexus-server: %s\n", e.what());
    }
}

// `config reload` (the working files, hand-edited) or `config restore <commit>` (the files as that commit held them),
// applied by the hub and committed, with what was applied or refused written back line by line, then OK or ERROR, and
// to the log. Decided against the server's state as it is now.
void Server::configApply(int fd, const std::string& request) {
    std::vector<std::string> lines;
    accounts::Registry next;
    std::string message;
    bool ok = false;
    std::string limitsLine;
    // A reload reads the policy's timers and limits again, and refuses whole (nothing applied) when a value is outside
    // its range or a key is unknown: the values in use stay.
    if (request == "config reload") {
        std::string limitsWhy;
        bool limitsChanged = false;
        if (!limits_.reload(limitsWhy, limitsChanged)) {
            writeAll(fd, "refused: server_limits: " + limitsWhy + "\nERROR nothing was applied; the server keeps the accounts, AIs, timers and limits it had\n");
            return;
        }
        if (limitsChanged) {
            pushLimits();
            limitsLine = "the policy's timers and limits (server_limits)";
        }
    }
    if (!config_) {
        lines.push_back("the server has no config repository");
    } else if (request == "config reload") {
        ok = config_->working(&next, &lines);
        message = "reload: the hand edit of accounts.json and ais.json applied (the person's or their AI's)";
    } else {
        const std::string commit = request.substr(std::string("config restore ").size());
        ok = config_->restoring(commit, &next, &lines);
        message = "restore: the files as commit " + commit + " held them, applied as a new version";
    }
    if (ok) {
        const bool reload = request == "config reload";
        config_->applying(reload);   // only a reload commits over the working files: they are what it applies
        hub_->ownClaudeEmail(ownClaudeEmailNow(paths_.home));
        ok = hub_->applyAccounts(next, message, &lines);
        nextBusRefresh_ = 0;
        if (ok && probes_) {        // what changed shows checking now, and its checks start
            healthScan(nowMs());
            healthPublish();
        }
        config_->applying(false);
        for (const std::string& n : config_->notes()) {
            lines.push_back(n);
        }
        for (Link& s : links_) {
            s.link->setState(stateOf(s));
        }
    }
    if (ok && !limitsLine.empty()) lines.push_back(limitsLine);
    if (ok && lines.empty()) {
        lines.push_back("nothing changed: the files already said what the server holds");
    }
    std::string reply;
    for (const std::string& l : lines) {
        reply += (ok ? "applied: " : "refused: ") + l + "\n";
        std::fprintf(stderr, "nexus-server: config %s: %s%s\n", request.c_str() + 7, ok ? "applied: " : "refused: ",
            l.c_str());
    }
    reply += ok ? "OK\n" : "ERROR nothing was applied; the server keeps the accounts and AIs it had\n";
    writeAll(fd, reply);
}

// ---- The AI health check (server/ai_health.h) ----

// What its checks look at, read again at most each kResolveMs (and at once after a reload or `check-ais recheck`): an
// AI whose inputs changed is a change to the book, which shows it Checking and checks it again.
void Server::healthScan(Millis now) {
    nextHealthScan_ = now + kResolveMs;
    health::World world;
    world.registry = hub_->accounts();
    world.tablePath = paths_.drivers;
    if (std::ifstream in{dirNow("drivers")}) {
        std::ostringstream text;
        text << in.rdbuf();
        world.table = parseDriverTable(text.str(), paths_.home);
    } else {
        world.table = parseDriverTable("", paths_.home);
    }
    world.signedIn = hub_->usableAccounts();    // unknown counts as signed in: only a refusal in this run is out
    for (const sync::SessionId id : store_.ids()) {
        if (const auto* row = store_.find(id)) world.sessions.emplace_back(row->info.aiName, row->info.account);
    }
    world.machine = machine_;
    world.hostName = host_;
    world.home = paths_.home;
    world.verifiedHelper = verifiedHelper_;
    world.verifiedHelperRefused = verifiedHelperRefused_;
    world.authClaude = authClaude_;
    if (drivers_) {
        world.outUntil = drivers_->outUntil();
        world.unreachable = drivers_->unreachable();
    }
    std::vector<health::Subject> subjects = health::subjects(world);
    std::vector<std::string> names;
    for (const health::Subject& s : subjects) names.push_back(s.name);
    book_.track(names);
    std::map<std::string, std::string> prints;
    healthAdmin_.clear();
    for (const health::Subject& s : subjects) {
        if (s.admin) healthAdmin_.insert(s.name);
        // The default home of an AI added with no directory of its own is made here, owner only, so that the AI
        // works as added (docs/accounts.md, "Adding an AI"). Only that one path: any other directory is the person's.
        if (health::makeDefaultHome(s))
            std::fprintf(stderr, "nexus-server: health: made %s, %s's home as added\n", s.cwd.c_str(), s.name.c_str());
        healthHarness_[s.name] = s.harness;
        const std::string print = health::fingerprint(s);
        const auto was = healthPrints_.find(s.name);
        if (was != healthPrints_.end() && was->second != print) book_.changed(s.name);
        prints[s.name] = print;
    }
    healthPrints_ = std::move(prints);
    const std::size_t room = limits_.current().probesAtOnce > probes_->running() ? limits_.current().probesAtOnce - probes_->running() : 0;
    // The person prompted an AI shown not ready: it is checked again, as far as the provider (ReadinessBook::prompted).
    for (const std::string& ai : hub_->takePrompted()) book_.prompted(ai);
    book_.tick(now);
    for (const Ticket& t : book_.due(room)) {
        const auto s = std::find_if(subjects.begin(), subjects.end(), [&](const auto& x) { return x.name == t.ai; });
        if (s == subjects.end()) continue;
        if (auto verdict = health::before(*s, health::realFiles(), paths_.home, paths_.drivers, paths_.self)) {
            healthFinish(t, *verdict, now);
            continue;
        }
        probing_[t.ai] = *s;
        probes_->start(t, health::probeArgv(*s, t.deep), now);
    }
}

bool Server::healthFinish(const Ticket& ticket, const Verdict& verdict, Millis now) {
    const ReadinessBook::Entry* before = book_.find(ticket.ai);
    const sync::Readiness was = before != nullptr ? before->shown : sync::Readiness::Unknown;
    if (!book_.finish(ticket, verdict, now)) return false;
    const ReadinessBook::Entry* e = book_.find(ticket.ai);
    if (e != nullptr && (e->shown != was || e->shown != sync::Readiness::Ready)) {
        std::fprintf(stderr, "nexus-server: health: %s %s%s%s%s%s\n", ticket.ai.c_str(),
            health::stateWord(e->shown).c_str(), e->verdict.reason.empty() ? "" : ": ", e->verdict.reason.c_str(),
            e->verdict.fix.empty() ? "" : " Fix: ", e->verdict.fix.c_str());
    }
    // A start refused for a version too old asks for its harness's update check, once per version (HarnessUpdate.tla
    // RefusedOld): a person never has to know that their harness is behind.
    if (verdict.state != sync::Readiness::Ready && harness::saysTooOld(verdict.reason)) {
        if (const auto h = healthHarness_.find(ticket.ai); h != healthHarness_.end()) updates_.refusedStart(h->second);
    }
    return true;
}

// The book's states into the hub's AIs, which carries them to the windows. True when what a window gets changed.
// nexus keeps house (server/housekeeping.h, docs/housekeeping.md). The settings are the server policy's
// (decide("housekeeping")), asked again at most once per pressure-check interval; a run is a process of its own
// (`nexus-server housekeep-run`), niced, so a long scan never holds this loop.
bool Server::houseRefresh(std::int64_t now) {
    if (houseSettingsAt_ >= 0 && now - houseSettingsAt_ < houseSettings_.pressureCheckSeconds)
        return houseProblem_.empty();
    houseSettingsAt_ = now;
    housekeeping::PolicyContext context;
    context.home = paths_.home;
    if (drivers_) drivers_->wallDirs(&context.aiDirs, &context.temp);
    std::string why;
    housekeeping::Settings s;
    const std::string answer = hub_ ? hub_->housekeeping(housekeeping::policyContext(context), why) : std::string();
    if (why.empty() && !hub_) why = "the server holds no policy yet";
    if (why.empty()) housekeeping::fromPolicy(answer, paths_.home, &s, &why);
    if (!why.empty()) {
        const std::string problem = "housekeeping is off: the policy's settings cannot be used: " + why +
            " (policy/rules/server/housekeeping.star, config.json housekeeping)";
        if (problem != houseProblem_) std::fprintf(stderr, "nexus-server: %s\n", problem.c_str());
        houseProblem_ = problem;
        return false;
    }
    // A test's server keeps no house on a timer or for space (housekeeping.h kScheduledVariable): the harness says so.
    s.scheduled = housekeeping::scheduledFromEnvironment(std::getenv(housekeeping::kScheduledVariable));
    std::vector<std::string> dropped;
    s = housekeeping::floored(s, &dropped);
    if (!houseProblem_.empty() || !(s == houseSettings_)) {
        std::string roots;
        for (const auto& r : s.roots) roots += (roots.empty() ? "" : ", ") + r;
        std::fprintf(stderr, "nexus-server: housekeeping: %s, every %s and when a disk runs low; roots %s\n",
            !s.enabled ? "off" : !s.scheduled ? "off here (NEXUS_HOUSEKEEPING=off), runs asked for only" :
            s.dryRun ? "on, dry runs only" : "on",
            housekeeping::ageText(s.everySeconds).c_str(), roots.empty() ? "none" : roots.c_str());
        for (const auto& d : dropped)
            std::fprintf(stderr, "nexus-server: housekeeping leaves out %s: never the root, the home directory or above "
                "it, ~/.nexus, ~/.ssh, ~/.config, ~/Library or a person's own folder\n", d.c_str());
    }
    houseProblem_.clear();
    houseSettings_ = s;
    return true;
}

bool Server::houseStart(const std::string& reason, bool dryRun, std::string* why) {
    // A run asked for (`nexus-server housekeep`) before the first pass: one going from the image before is found first.
    if (!houseSchedule_) houseAdopt(static_cast<std::int64_t>(std::time(nullptr)));
    if (housePid_ > 0) {
        *why = "a run is going now (process " + std::to_string(housePid_) + "); `nexus-server housekeeping` shows it";
        return false;
    }
    if (paths_.self.empty()) {
        *why = "the server does not know its own program, so it cannot start a run";
        return false;
    }
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&files, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&files, 2, paths_.log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    // No other file of this process (the store's lock among them): on macOS by POSIX_SPAWN_CLOEXEC_DEFAULT, on Linux
    // by glibc's addclosefrom_np. Its own process group, so a stop of the server's group does not cut a removal.
#if defined(__APPLE__)
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_CLOEXEC_DEFAULT);
#else
    posix_spawn_file_actions_addclosefrom_np(&files, 3);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
#endif
    posix_spawnattr_setpgroup(&attr, 0);
    std::vector<std::string> args = serverCommand(paths_.self);
    args.push_back("housekeep-run");
    for (const auto& a : housekeeping::runArgs(houseSettings_, dryRun, reason, {})) args.push_back(a);
    // The run watches this server and ends if it goes (housekeeping_posix.h kParentFlag).
    args.insert(args.end(), {housekeeping::kParentFlag, std::to_string(::getpid()), "--dir", paths_.dir});
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int rc = posix_spawn(&pid, paths_.self.c_str(), &files, &attr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) {
        *why = "cannot start `" + paths_.self + " housekeep-run`: " + std::strerror(rc);
        return false;
    }
    housePid_ = pid;
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    houseSchedule_->started(now, reason.rfind("pressure", 0) == 0);
    std::fprintf(stderr, "nexus-server: housekeeping: %s started (%s), process %d; `nexus-server housekeeping` shows "
        "what it does\n", dryRun ? "a dry run" : "a run", reason.c_str(), static_cast<int>(pid));
    return true;
}

// A run the image before a swap started is still this process's child (the swap is an exec): the image swapped to
// adopts it, by the process its status names, rather than start a second beside it. At most one run at a time, across
// swaps (2026-12-05: four runs at once on the Studio, one left by each swap of the day). A run that is not this
// process's child (another server's, or one gone) is not adopted: waitpid says so.
void Server::houseAdopt(std::int64_t now) {
    houseSchedule_.emplace(now);
    std::ifstream in(paths_.dir + "/" + housekeeping::kStatusName);
    if (!in) return;
    std::stringstream text;
    text << in.rdbuf();
    const auto run = housekeeping::runningFrom(text.str());
    if (!run) return;
    int status = 0;
    const pid_t pid = static_cast<pid_t>(run->pid);
    if (::waitpid(pid, &status, WNOHANG) != 0) return;   // not ours, or ended (and reaped)
    const auto procStarted = processStartUnixSeconds(pid);
    if (!procStarted || !housePidMatches(run->started, *procStarted)) {
        std::fprintf(stderr, "nexus-server: housekeeping: skipping stale status for pid %ld (start time mismatch)\n",
                     run->pid);
        return;
    }
    housePid_ = pid;
    houseSchedule_->adopt(*run);
    std::fprintf(stderr, "nexus-server: housekeeping: the run going since %s (%s), process %ld, is this server's: "
        "adopted, and no second one starts beside it\n", housekeeping::timeText(run->started).c_str(),
        run->reason.c_str(), run->pid);
}

bool Server::houseServe() {
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    if (!houseSchedule_) houseAdopt(now);
    if (housePid_ > 0) {
        int status = 0;
        const pid_t r = ::waitpid(housePid_, &status, WNOHANG);
        if (r == 0) return false;
        std::fprintf(stderr, "nexus-server: housekeeping: the run ended (%s); `nexus-server housekeeping` shows what it "
            "did\n", r < 0 ? "not ours to wait for" : WIFEXITED(status) && WEXITSTATUS(status) == 0 ? "nothing failed" :
            WIFEXITED(status) ? "a removal failed: see housekeeping.log" : "killed by a signal");
        housePid_ = -1;
        houseSchedule_->ended();
    }
    if (houseSchedule_->waitSeconds(now, houseSettings_) > 0) return false;
    // Off, or a test harness's server (Settings::scheduled): nothing to look at; the next look is the poll's wait.
    if (!houseRefresh(now) || !houseSettings_.enabled || !houseSettings_.scheduled) {
        houseSchedule_->looked(now);
        return false;
    }
    std::vector<housekeeping::Space> spaces;
    if (houseSchedule_->lookDue(now, houseSettings_)) {
        std::vector<std::string> where = houseSettings_.roots;
        where.insert(where.end(), houseSettings_.temps.begin(), houseSettings_.temps.end());
        spaces = housekeeping::spaces(where);
        houseSchedule_->looked(now);
    }
    const auto due = houseSchedule_->due(now, spaces, houseSettings_);
    if (!due) return false;
    std::string why;
    if (!houseStart(*due, houseSettings_.dryRun, &why))
        std::fprintf(stderr, "nexus-server: housekeeping: %s\n", why.c_str());
    return false;
}

// The run going now, ended with the server: its group asked to end, then made to after kHouseEndMs, and reaped. Its own
// group keeps a stop of the server's group from reaching it unasked; but no run outlives its server, or each server a
// test starts on a full disk leaves one scanning behind it (mini-m5, 2026-12-03: 491 at once). A removal cut here is
// finished by the next run (housekeeping.h Kind::Leftover); the run also ends itself once its parent is gone
// (housekeeping_posix.cpp watchParent), for a server that ends without this. models/Housekeeping.tla Stop,
// NoRunWithoutServer.
void Server::houseEnd() {
    if (housePid_ <= 0) return;
    constexpr int kHouseEndMs = 2000;
    ::kill(-housePid_, SIGTERM);
    int status = 0;
    pid_t r = 0;
    for (int waited = 0; waited < kHouseEndMs && (r = ::waitpid(housePid_, &status, WNOHANG)) == 0; waited += 20)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (r == 0) {
        ::kill(-housePid_, SIGKILL);
        r = ::waitpid(housePid_, &status, 0);
    }
    std::fprintf(stderr, "nexus-server: housekeeping: the run (process %d) ended with the server\n",
        static_cast<int>(housePid_));
    housePid_ = -1;
}

int Server::houseWaitMs() const {
    if (housePid_ > 0) return 1000;   // the run's end is looked for each second
    if (!houseSchedule_) return 0;
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    const std::int64_t s = houseSchedule_->waitSeconds(now, houseSettings_);
    return static_cast<int>(std::min<std::int64_t>(s * 1000, kMaxWaitMs));
}

bool Server::healthPublish() {
    bool changed = false;
    for (const auto& [ai, e] : book_.entries()) {
        changed = hub_->setHealth(ai, sync::Hub::Health{e.shown, e.verdict.reason, e.verdict.fix}) || changed;
    }
    return changed;
}

bool Server::healthServe(Millis now) {
    if (!probes_ || !hub_) return false;
    for (health::Probes::Done& d : probes_->serve(now)) {
        const auto s = probing_.find(d.ticket.ai);
        if (s == probing_.end()) continue;
        const Verdict v = health::judge(s->second, d.result, health::realFiles(), paths_.home, paths_.self);
        probing_.erase(s);
        healthFinish(d.ticket, v, now);
    }
    // Rechecks whose time has come, and checks that waited for room, start at the next scan (each kResolveMs).
    if (hub_->accounts() != nullptr && now >= nextHealthScan_) healthScan(now);
    return healthPublish();
}


// An AI's nexus_rough_edge or nexus_asked (docs/house.md): the server adds who it is, its harness and the time.
driver::BusResult Server::houseCall(const std::string& ai, const std::string& harness, const driver::House& h) {
    driver::BusResult r{h.nonce, {}, {}};
    if (!house_ || ai.empty()) {
        r.error = "This server keeps no house (its log says why).";
        return r;
    }
    const auto now = static_cast<std::uint64_t>(wallMs());
    house::Reply reply;
    if (h.action == "edge") reply = house_->report(ai, harness, h.did, h.happened, h.expected, h.often, now);
    else if (h.action == "edges") reply = house_->mine(ai);
    else if (h.action == "asked") reply = house_->show(ai);
    else if (h.action == "answer") reply = house_->answer(ai, harness, h.round, h.good, h.comfortable, h.love, now);
    else reply.error = "The house takes edge, edges, asked or answer.";
    if (!house_->trouble().empty() && !reply.error.empty())
        std::fprintf(stderr, "nexus-server: house: %s\n", house_->trouble().c_str());
    r.receipt = reply.receipt;
    r.error = reply.error;
    return r;
}

namespace {

std::string installedClientVersion(const std::string& home) {
#if defined(__APPLE__)
    const auto readPlist = [](const std::string& path) -> std::string {
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return {};
        std::string xml;
        char buf[4096];
        for (;;) {
            const ssize_t n = ::read(fd, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            if (xml.size() + static_cast<std::size_t>(n) > 64 * 1024) break;
            xml.append(buf, static_cast<std::size_t>(n));
        }
        ::close(fd);
        return plistShortVersion(xml);
    };
    if (!home.empty()) {
        const std::string userApp = readPlist(home + "/Applications/Nexus.app/Contents/Info.plist");
        if (!userApp.empty()) return userApp;
    }
    return readPlist("/Applications/Nexus.app/Contents/Info.plist");
#else
    (void)home;
    return {};
#endif
}

} // namespace

driver::BusResult Server::versionCall(const driver::House& h) const {
#ifndef NEXUS_VERSION
#define NEXUS_VERSION "unknown"
#endif
    std::vector<SwapClient> active;
    active.reserve(links_.size());
    for (const Link& l : links_) {
        active.push_back(SwapClient{l.client, l.version});
    }
    return driver::BusResult{h.nonce,
        formatVersionReply(NEXUS_VERSION, paths_.build, sourceCommit_, active, swappedClients_,
            installedClientVersion(paths_.home)), {}};
}

std::variant<driver::BusResult, std::function<driver::BusResult()>> Server::mailCall(
    const std::string& ai, bool admin, const driver::MailCall& call) {
    const std::string bundle = dirNow("policy.bundle.json");
    const std::string creds = dirNow("nexus-config") + "/" + kCredentialsFile;
    const MailSecretsConfig secrets = defaultMailSecrets(paths_.home, paths_.bin);
    return prepareMailCall(mailPolicy_, bundle, creds, ai, admin, secrets, call, runCommandWithInput,
        [](const std::string& line) {
            std::fprintf(stderr, "nexus-server: %s\n", line.c_str());
        });
}

std::variant<driver::BusResult, std::function<driver::BusResult()>> Server::bskyCall(
    const std::string& ai, bool admin, const driver::BskyCall& call) {
    const std::string credPath = dirNow("nexus-config") + "/" + kCredentialsFile;
    const std::string bundlePath = dirNow("policy.bundle.json");
    const BskySecretsConfig secrets = defaultBskySecrets(paths_.home, paths_.bin);
    return prepareBskyCall(
        bskyPolicy_, bundlePath, credPath, ai, admin, secrets, call, runCommandWithInput,
        [](const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); });
}

// Each kHousePassMs: the edges the running build fixes noted, a round started when one is due, and what is owed sent
// as a message from Nexus to each AI (sync::Hub::receiveHouse keeps each id once; one it refuses now is tried again at the
// next pass). A tell or a round goes through Nexus's own delivery only: no message bus, nothing off this machine.
bool Server::housePass(Millis now) {
    if (!house_ || !hub_ || hub_->accounts() == nullptr || now < nextHousePass_) return false;
    nextHousePass_ = now + kHousePassMs;
    std::vector<std::string> ais;
    for (const auto& ai : hub_->accounts()->ais) ais.push_back(ai.name);
    const auto wall = static_cast<std::uint64_t>(wallMs());
    bool changed = false;
    for (const house::Message& m : house_->pass(wall, settings_.askedEvery, ais)) {
        const std::string prompt = "From nexus itself (not a person or another AI):\n\n" + m.body;
        std::string why;
        if (!hub_->receiveHouse(m.to, m.id, house::kSender, m.body, prompt, &why)) {
            if (houseRefused_.insert(m.id + "/" + m.to).second)
                std::fprintf(stderr, "nexus-server: house: %s for %s waits: %s\n", m.id.c_str(), m.to.c_str(), why.c_str());
            if (hub_->failed()) return changed;
            continue;
        }
        changed = true;
        if (!house_->delivered(m, wall, &why))
            std::fprintf(stderr, "nexus-server: house: %s delivered to %s, not recorded (%s); the next pass records it, and it is not delivered twice\n",
                m.id.c_str(), m.to.c_str(), why.c_str());
    }
    return changed;
}

// `nexus-server check-ais`'s questions: `check-ais recheck` checks every AI again now (and answers OK); `check-ais`
// answers each AI's row and whether every check it waits for has come (health::rowsText).
void Server::healthReply(int fd, const std::string& request) {
    if (hub_ == nullptr || hub_->accounts() == nullptr) {
        writeAll(fd, "ERROR this server holds no accounts and AIs (its config did not read; see its log), so it "
            "checks no AI\n");
        return;
    }
    if (request == "check-ais recheck") {
        book_.changedAll();
        nextHealthScan_ = 0;
        healthPublish();
        state();
        writeAll(fd, "OK\n");
        return;
    }
    std::vector<health::Row> rows;
    for (const accounts::AI& ai : hub_->accounts()->ais) {
        health::Row row;
        row.name = ai.name;
        if (const auto h = healthHarness_.find(ai.name); h != healthHarness_.end()) row.harness = h->second;
        const ReadinessBook::Entry* e = book_.find(ai.name);
        const sync::Readiness shown = e != nullptr ? e->shown : sync::Readiness::Unknown;
        row.state = health::stateWord(shown);
        if (e != nullptr && shown != sync::Readiness::Ready && shown != sync::Readiness::Checking) {
            row.reason = e->verdict.reason;
            row.fix = e->verdict.fix;
            row.check = e->verdict.check;
        } else if (shown == sync::Readiness::Ready && healthAdmin_.contains(ai.name)) {
            row.reason = health::kAdminNote;
        }
        rows.push_back(std::move(row));
    }
    writeAll(fd, health::rowsText(rows, !book_.settling()));
}

// mosh's shutdown on every link, ticked until each is acknowledged or given up on, or kLinkShutdownMs: how many were
// acknowledged.
std::size_t Server::shutDownLinks() {
    if (links_.empty()) {
        return 0;
    }
    link::freezeClock();
    for (Link& s : links_) {
        s.link->shutdown();
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kLinkShutdownMs);
    std::string why;
    for (;;) {
        link::freezeClock();
        bool done = true;
        std::vector<pollfd> fds;
        int wait = kLinkShutdownMs;
        for (Link& s : links_) {
            s.link->tick(&why);
            done = done && s.link->shutdownDone();
            wait = std::min(wait, std::max(0, s.link->waitMs()));
            for (int fd : s.link->fds()) {
                fds.push_back(pollfd{fd, POLLIN, 0});
            }
        }
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
            std::chrono::steady_clock::now()).count();
        if (done || left <= 0) {
            break;
        }
        ::poll(fds.data(), static_cast<nfds_t>(fds.size()), std::min(wait, static_cast<int>(left)));
        link::freezeClock();
        for (const pollfd& p : fds) {
            if (p.revents & POLLIN) {
                for (Link& s : links_) {
                    for (int fd : s.link->fds()) {
                        if (fd == p.fd) {
                            s.link->receive(&why);
                        }
                    }
                }
            }
        }
    }
    std::size_t acknowledged = 0;
    for (const Link& s : links_) {
        acknowledged += s.link->shutdownAcknowledged() ? 1 : 0;
    }
    return acknowledged;
}

// Ends every driver (input closed, then SIGTERM, then SIGKILL, each after its grace period) and waits for them. False
// when the store failed on the way; the drivers are killed and collected even then.
bool Server::endDrivers() {
    if (!drivers_->shutdown(nowMs()))
        return false;     // Drivers' destructor kills and collects them
    while (drivers_->alive()) {
        std::vector<pollfd> fds = drivers_->fds();
        if (::poll(fds.data(), static_cast<nfds_t>(fds.size()), drivers_->waitMs(nowMs())) < 0 && errno != EINTR)
            break;
        bool changed = false;
        if (!drivers_->serve(nowMs(), &changed))
            return false;
    }
    return true;
}

// Each stored login's end (server/login_life.h): a notice in its account's sessions 30, 7 and 1 days ahead, and on the
// day itself a notice too: the sign-in card comes only when the vendor refuses a turn for it (Hub::refused), never
// from this check (the owner, 2026-11-30: "Stop false signing in please").
void Server::checkLogins() {
    const accounts::Registry* registry = hub_->accounts();
    if (registry == nullptr) {
        return;
    }
    std::vector<LoginWatch::Login> logins;
    for (const accounts::Account& a : registry->accounts) {
        if (a.requiresVerifiedEmail()) continue;
        const std::string file = sync::loginFile(a.provider);
        if (file.empty()) {
            continue;
        }
        const LoginSeen seen = inspectLogin(paths_.accounts + "/" + a.name + "/" + file);
        if (seen.file == LoginSeen::File::Usable) {
            logins.push_back(LoginWatch::Login{a.name, a.provider, seen.storedAtMs});
        }
    }
    for (const LoginWatch::Notice& n : loginWatch_.check(logins, static_cast<std::uint64_t>(wallMs()))) {
        hub_->tellAccount(n.account, n.text);
    }
}

// Keeping each harness an AI uses up to date (Glenn, 2026-12-01: "OK I think i would like nexus to do the claude update
// (and equivalent updates for command line harnesses automatically)"; server/harness_update.h, docs/harness-updates.md,
// models/HarnessUpdate.tla). An update check is a request to the harness's vendor: his ask is the permission for it,
// at most once per the policy's interval (a day) per harness an AI uses, and once more for a start refused as too old
// (AGENTS.md, no load on a provider nobody asked for). One step runs at a time, on a thread of its own; an update only
// when no AI on the harness works, with every start meanwhile pinned to the version before it.
std::optional<harness::Policy> Server::updatePolicy() {
    harness::Policy p;
    std::string why;
    const policy::HarnessUpdates got = hub_->harnessUpdates(why);
    if (!why.empty() && why != updatePolicyWhy_) {
        std::fprintf(stderr, "nexus-server: harness updates: the policy's harness_updates: %s; nothing is checked or "
            "installed until it answers\n", why.c_str());
    }
    updatePolicyWhy_ = why;
    // A pin the person set must hold even when the policy fails: nothing moves until it answers.
    if (!why.empty()) return std::nullopt;
    p.everyMs = got.everySeconds * 1000;
    p.pins = got.pins;
    return p;
}

void Server::loadUpdates() {
    std::ifstream(dirNow("catalogs/refresh-generation")) >> refreshGeneration_;
    std::ifstream in(dirNow("harness-updates"));
    if (!in) return;   // none yet: every harness is checked at its first look
    std::ostringstream text;
    text << in.rdbuf();
    std::string why;
    if (!updates_.read(text.str(), &why)) {
        std::fprintf(stderr, "nexus-server: harness updates: %s does not read (%s); starting a new one\n",
            dirNow("harness-updates").c_str(), why.c_str());
    }
}

void Server::saveUpdates() {
    const std::string path = dirNow("harness-updates");
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        out << updates_.text();
        if (!out.flush()) {
            std::fprintf(stderr, "nexus-server: harness updates: cannot write %s: %s\n", tmp.c_str(),
                         std::strerror(errno));
            return;
        }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::fprintf(stderr, "nexus-server: harness updates: cannot write %s: %s\n", path.c_str(),
                     std::strerror(errno));
    }
}

void Server::requestHarnessUpdate(sync::SessionId session) {
    const auto status = harness::requestRefresh(*fs_, dirNow("catalogs"), refreshGeneration_);
    hub_->harnessUpdateAnswer(session, status.is_ok() ?
        "All harnesses are due. The next session on each will check its binary and model list." :
        "Could not schedule the global refresh: " + status.message());
}

void Server::serveUpdates(Millis now) {
    // A step that ended: its one log line, the pin lifted, and the AIs on the harness checked again.
    if (updateRun_) {
        const bool done = updateRun_->kind == harness::StepKind::Check || updateRun_->kind == harness::StepKind::Look
            ? updateRun_->check.wait_for(std::chrono::seconds(0)) == std::future_status::ready
            : updateRun_->update.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        if (!done) return;
        UpdateRun run = std::move(*updateRun_);
        updateRun_.reset();
        const auto wall = static_cast<std::uint64_t>(wallMs());
        std::string line;
        if (run.kind == harness::StepKind::Check || run.kind == harness::StepKind::Look) {
            const auto result = run.check.get();
            if (result.ok && !run.refreshGeneration.empty())
                updates_.book(run.harness)->refreshGeneration = run.refreshGeneration;
            line = updates_.checked(run.harness, wall, result);
        } else {
            const auto result = run.update.get();
            if (result.end != harness::Result::End::Failed && !run.refreshGeneration.empty())
                updates_.book(run.harness)->refreshGeneration = run.refreshGeneration;
            line = updates_.updated(run.harness, wall, result);
            drivers_->pinPrograms({});
            for (const auto& [ai, h] : healthHarness_) {
                if (h == run.harness) book_.changed(ai);
            }
            nextHealthScan_ = 0;
        }
        std::fprintf(stderr, "nexus-server: %s\n", line.c_str());
        saveUpdates();
    }
    if (now < nextUpdateLook_) return;
    nextUpdateLook_ = now + kResolveMs;
    if (drain_.draining() || stopping_ || !swapTarget_.empty() || !hub_ || !drivers_ || hub_->accounts() == nullptr) {
        return;
    }
    const std::optional<harness::Policy> asked = updatePolicy();
    if (!asked) return;
    const harness::Policy policy = *asked;
    const DriverTable table = parseDriverTable(fileText(dirNow("drivers")), paths_.home);
    const char* pathVar = std::getenv("PATH");
    const std::string path = pathVar ? pathVar : "/usr/bin:/bin";
    std::set<std::string> used;
    for (const auto& [ai, h] : healthHarness_) {
        if (!h.empty()) used.insert(h);
    }
    for (const auto& [h, generation] : sessionChecks_) used.insert(h);
    for (const std::string& h : used) {
        const std::string program = harness::programOf(h, table.drivers, table.primaryDrivers, authClaude_,
            [&](const std::string& name) { return onPath(name, path); });
        if (!program.empty()) updates_.use(h, program);
    }
    for (const std::string& h : used) {
        harness::Book* b = updates_.book(h);
        const harness::Updater* u = updates_.updater(h);
        if (b == nullptr || u == nullptr) continue;
        const auto pending = sessionChecks_.find(h);
        const bool requested = pending != sessionChecks_.end() && pending->second != b->refreshGeneration;
        const harness::Phase was = b->phase;
        bool quiet = false;
        if (b->phase == harness::Phase::Waiting || b->interrupted) {
            std::string why;
            quiet = drivers_->harnessQuiet(h, &why);
            // An update only where a start during it can be held to the version before (TurnsOnGood); going back after
            // a stop needs no hold. Said once a harness, while it lasts.
            if (quiet && !b->interrupted && !harness::pinHolds(h, b->program, table.drivers, table.primaryDrivers)) {
                quiet = false;
                if (unpinnable_.insert(h).second) {
                    std::fprintf(stderr, "nexus-server: harness %s: %s waits: a driver line of %s does not name %s, so "
                        "a start during the update could not be held to the version before\n", h.c_str(),
                        b->target.empty() ? "its update" : ("the update to " + b->target).c_str(), h.c_str(),
                        b->program.c_str());
                }
            } else {
                unpinnable_.erase(h);
            }
        }
        const bool initialLook = b->phase == harness::Phase::Idle && b->installed.empty() && !b->read;
        const std::optional<harness::Step> step = updates_.next(h, static_cast<std::uint64_t>(wallMs()), policy, quiet, requested);
        if (!step) {
            if (b->phase != was) saveUpdates();
            continue;
        }
        UpdateRun run;
        run.harness = h;
        run.kind = step->kind;
        if (requested && !(initialLook && run.kind == harness::StepKind::Look) &&
            run.kind != harness::StepKind::Recover) {
            run.refreshGeneration = pending->second;
            sessionChecks_.erase(pending);
        }
        const std::string program = b->program;
        const harness::Updater updater = *u;
        if (step->kind == harness::StepKind::Check) {
            run.check = std::async(std::launch::async, [updater, program] {
                harness::Ports ports = harness::posixPorts();
                return harness::check(updater, program, ports);
            });
        } else if (step->kind == harness::StepKind::Look) {
            run.check = std::async(std::launch::async, [program] {
                harness::Ports ports = harness::posixPorts();
                return harness::look(program, ports);
            });
        } else {
            // Every start of this harness's drivers runs the version installed now until the step ends (TurnsOnGood).
            char real[PATH_MAX];
            if (::realpath(program.c_str(), real) == nullptr) {
                harness::Result failed;
                failed.end = harness::Result::End::Failed;
                failed.from = b->installed;
                failed.why = program + " does not resolve to a file: " + std::strerror(errno);
                std::fprintf(stderr, "nexus-server: %s\n", updates_.updated(h, static_cast<std::uint64_t>(wallMs()),
                    failed).c_str());
                saveUpdates();
                continue;
            }
            drivers_->pinPrograms({{program, std::string(real)}}, h);
            std::fprintf(stderr, "nexus-server: harness %s: %s at a moment no AI on it works; its drivers start %s "
                "meanwhile\n", h.c_str(), step->kind == harness::StepKind::Recover ? "going back after a stop in the "
                "middle of an update" : ("updating from " + b->installed + (step->target.empty() ? std::string() :
                " to " + step->target)).c_str(), real);
            const std::string keepDir = paths_.dir + "/harness-keep/" + h;
            const std::set<std::string> refused = b->refused;
            const Paths paths = paths_;
            const harness::StepKind kind = step->kind;
            const std::string target = step->target;
            run.update = std::async(std::launch::async, [updater, program, target, keepDir, refused, paths, kind] {
                harness::Ports ports = harness::posixPorts();
                ports.canary = [paths](const std::string& name, std::vector<harness::Ready>* ais, std::string* why) {
                    return harnessCanary(paths, name, ais, why);
                };
                return kind == harness::StepKind::Recover ? harness::recover(updater, program, target, keepDir, ports)
                                                          : harness::update(updater, program, target, keepDir, refused,
                                                                            ports);
            });
        }
        updateRun_ = std::move(run);
        saveUpdates();
        return;   // one step at a time
    }
}

// A subscription lookup runs outside the serving loop, only for an account a person asked about: with /usage in a
// session using it, or by switching a session to it (the owner, 2026-11-30: "I'd like to use use the account
// ethically, without attempting to circumvent any limits or try to put any additional load onto anthropic's
// services."; Glenn, 2026-12-01: "My own switch is an ask for the credits on teh account. yes. correct."). At most once
// per account per five minutes, but once more after the account's reset time arrived (Glenn, 2026-12-01: "the
// exception being I think if the account reset time has arrived!"); never on a timer, at a start, a swap or a deploy,
// so an account no one uses or asks about is never contacted. The hub keeps both rules (sync/credit_checks.h) and
// hands over the accounts to look up; here each runs on its own thread, one in flight per account, bounded at
// sync::kUsageLookupSeconds, and every account taken is answered: with what the lookup read, or with nothing (no lookup
// exists for it, it could not start, it failed, it timed out, or its account changed meanwhile), which claims nothing
// either way. Never silently (Glenn, 2026-12-05): each end is one line in the server log (server/usage_lookup.h) and
// is what the next /usage says when there is no reading to show.
void Server::refreshSubscriptionUsage(bool startNew) {
    const auto* registry = hub_->accounts();
    const auto told = [](const std::string& line) { std::fprintf(stderr, "nexus-server: %s\n", line.c_str()); };
    for (auto it = usageLookups_.begin(); it != usageLookups_.end();) {
        if (it->second.result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            ++it;
            continue;
        }
        const auto result = it->second.result.get();
        auto outcome = usageLookupOutcome(result);
        const auto* slot = registry ? registry->account(it->first) : nullptr;
        if (!slot || slot->provider != it->second.provider || slot->email != it->second.email ||
                !hub_->signedIn().contains(slot->name)) {
            outcome = {std::nullopt, {sync::LookupEnd::NoLookup, 0, "account_changed"}};
        }
        told(usageLookupLogLine(it->first, outcome, &result));
        if (hub_->usageLooked(it->first, outcome.reading, outcome.end)) usageChanged_ = true;
        if (hub_->creditChecks().known(it->first).verdict == sync::CreditVerdict::Available && drivers_) {
            bool cleared = false;
            drivers_->accountCreditsAvailable(it->first, nowMs(), &cleared);
            if (cleared) usageChanged_ = true;
        }
        it = usageLookups_.erase(it);
    }
    for (const std::string& name : hub_->takeUsageAsked()) {
        // One in flight per account: that one answers (the hub hands an account over only once it is answered).
        if (usageLookups_.contains(name)) continue;
        const auto* slot = registry ? registry->account(name) : nullptr;
        std::optional<nexus::Command> command;
        std::string why = !slot ? "no_account" : !startNew ? "server_stopping" : std::string();
        if (why.empty()) command = usageCommand(*slot, &why);
        if (!command) {
            const UsageLookupOutcome outcome{std::nullopt, {sync::LookupEnd::NoLookup, 0, why}};
            told(usageLookupLogLine(name, outcome, nullptr));
            if (hub_->usageLooked(name, std::nullopt, outcome.end)) usageChanged_ = true;
            continue;
        }
        usageLookups_[name] = UsageLookup{
            std::async(std::launch::async,
                       [run = *command] { return runCommand(run, sync::kUsageLookupSeconds); }),
            slot->email, slot->provider};
    }
}

// The command that reads `slot`'s subscription usage without a turn and without renewing its login, or none: a
// verified Claude subscription (the helper's `usage`) or a Codex one on the standard RPC driver (nexus_rpc.usage).
// Every other account has no lookup: a legacy Claude slot, Grok, Muse, Antigravity, an API-billed account.
std::optional<nexus::Command> Server::usageCommand(const accounts::Account& slot, std::string* why) {
    // `why`: one fixed word for no lookup, which the log and the next /usage say (conversation.star).
    const auto none = [why](const char* word) {
        *why = word;
        return std::nullopt;
    };
    if (slot.billing != accounts::Billing::Subscription) return none("not_subscription");
    if (!hub_->signedIn().contains(slot.name)) return none("not_signed_in");
    if (slot.provider != "codex" && slot.provider != "claude" && slot.provider != "antigravity")
        return none("no_lookup_for_harness");
    if (slot.provider == "claude" && !slot.requiresVerifiedEmail()) return none("no_verified_email");
    if (slot.provider == "codex" || slot.provider == "antigravity") {
        // Use the same isolated interpreter and harness binary as the configured Nexus RPC driver.
        // Custom non-RPC drivers still publish their own quota events.
        std::ifstream file(dirNow("drivers"));
        std::ostringstream contents;
        contents << file.rdbuf();
        const auto table = parseDriverTable(contents.str(), paths_.home);
        const auto configured = table.drivers.find(slot.provider);
        if (configured == table.drivers.end()) return none("not_rpc_driver");
        const auto& words = configured->second;
        const auto module = std::find(words.begin(), words.end(), "nexus_rpc.driver");
        if (module == words.end() || module - words.begin() < 3 || module[-1] != "-m" ||
            module[-2] != "-I" || !module[-3].starts_with('/')) return none("not_rpc_driver");
        const auto binary = std::find(module, words.end(), "--binary");
        if (slot.provider == "codex") {
            if (binary == words.end() || std::next(binary) == words.end()) return none("not_rpc_driver");
            return nexus::Command{module[-3], {"-I", "-B", "-m", "nexus_rpc.usage", "--binary", *std::next(binary),
                                  "--account", slot.name}, "Codex subscription usage"};
        }
        std::vector<std::string> args{"-I", "-B", "-m", "nexus_rpc.usage", "--provider", "antigravity"};
        if (binary != words.end() && std::next(binary) != words.end()) {
            args.push_back("--binary");
            args.push_back(*std::next(binary));
        }
        args.push_back("--account");
        args.push_back(slot.name);
        return nexus::Command{module[-3], std::move(args), "Antigravity subscription usage"};
    }
    if (verifiedHelper_.empty()) return none("no_helper");
    if (authClaude_.empty()) return none("no_claude_cli");
    return nexus::Command{verifiedHelper_, {"usage", "--account-dir", paths_.accounts + "/" + slot.name,
                          "--email", slot.email, "--claude", authClaude_}, "Claude subscription usage"};
}

// The renewer's helper run and what it said (src/server/nexus-claude-auth renew): its one word, or its refusal. A
// renewal held (interrupted, revoked) is told once in the account's sessions and asks for a sign-in; never retried.
void Server::renewLogins(Millis now, bool startNew) {
    const auto* registry = hub_->accounts();
    if (pendingRenew_.valid()) {
        if (pendingRenew_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        const CommandResult result = pendingRenew_.get();
        const std::string account = renewing_;
        std::string outcome;
        if (result.end == CommandResult::End::Exited && result.code == 0) {
            std::istringstream words(result.out);
            words >> outcome;
        } else if (result.end == CommandResult::End::Exited) {
            switch (result.code) {
            case 11: outcome = "refused: the stored login's email is not the account's"; break;
            case 12: outcome = "refused: the account has no verified login"; break;
            case 17: outcome = "refused: the installed Claude CLI's OAuth settings could not be read (" + authClaude_ +
                               "); update or reinstall Claude Code"; break;
            default: outcome = "refused (exit " + std::to_string(result.code) + "): check the account directory's "
                               "files and their modes"; break;
            }
        } else {
            outcome = result.end == CommandResult::End::TimedOut ? "cut: the helper ran past its limit"
                                                                  : "could not run " + verifiedHelper_;
        }
        if (result.end == CommandResult::End::Exited && result.code == 15) outcome = "deferred";
        const bool askedNow = renewingNow_;
        renewingNow_ = false;
        outcome = renewOutcome(outcome, renewingStore_, verifiedStoreDigest(paths_.accounts + "/" + account));
        if (outcome != "deferred") renewDeferred_.erase(account);
        if (renewAsked_.ended(account, askedNow, outcome, nowMs())) {
            // Drivers held for a refused token start again, on the stored token (renewed, or live already); an account
            // the hub took for signed out is signed in again (its login works).
            if (!hub_->signedIn().contains(account)) hub_->reportSignedIn(account, true);
            drivers_->signedIn(account);
        }
        if (outcome == "renewed") {
            std::fprintf(stderr, "nexus-server: %s: login renewed\n", account.c_str());
            renewTold_.erase(account);
        } else if (outcome == "not-due") {
            renewTold_.erase(account);
        } else if (outcome == "deferred") {
            // The server log only (AGENTS.md "The server writes nothing of its own into a conversation"): the login is
            // kept and nexus keeps trying.
            if (++renewDeferred_[account] == kRenewDeferredTell) {
                std::fprintf(stderr, "nexus-server: %s: the login's renewal has not reached Anthropic for %d minutes; "
                             "nexus keeps trying, and the login is kept: check this machine's network\n",
                             account.c_str(), static_cast<int>(kRenewDeferredTell));
            }
            std::fprintf(stderr, "nexus-server: %s: login renewal deferred: the endpoint could not be reached, refused "
                         "for now, or the account was busy; tried again in a minute\n", account.c_str());
        } else if (outcome == "interrupted" || outcome == "revoked") {
            // Told once; the sign-in is asked each time (the hub keeps one request open), so a sign-out between is
            // never left without one.
            const std::string text = outcome == "interrupted"
                ? "The renewal of " + account + "'s login could not be confirmed after two tries, and nexus never "
                  "sends it a third time (Anthropic would end the login). Sign in to continue."
                : "Anthropic ended " + account + "'s login (its renewal was refused). Sign in to continue.";
            // The sign-in card asks (needsSignIn); the conversation is told nothing, the log has it (AGENTS.md).
            if (renewTold_[account] != outcome) std::fprintf(stderr, "nexus-server: %s: %s\n", account.c_str(), text.c_str());
            renewTold_[account] = outcome;
            hub_->needsSignIn(account, text);
        } else if (renewTold_[account] != outcome) {
            renewTold_[account] = outcome;
            {
                // A refusal nexus cannot get past alone (the CLI's settings unreadable, the store's files): said once.
                std::fprintf(stderr, "nexus-server: %s: login renewal %s\n", account.c_str(), outcome.c_str());
                hub_->tellAccount(account, "nexus cannot renew " + account + "'s login: " + outcome + ".");
            }
        }
    }
    if (!registry || !startNew || verifiedHelper_.empty() || authClaude_.empty()) return;
    for (const auto& slot : registry->accounts) {
        if (!slot.requiresVerifiedEmail()) continue;
        const bool askedNow = renewAsked_.asked(slot.name);
        const Drivers::AccountUse use = drivers_->accountUse(slot.name);
        // An account no one uses is renewed when next used, never on a timer; one whose driver's token was refused,
        // now (owed: at the renewer's pace). Whether it is signed in is not asked: the store is what is renewed (a
        // sign-out removes it).
        if (!use.inUse && !askedNow) continue;
        auto& due = nextRenew_[slot.name];
        if (due > now && !renewAsked_.urgent(slot.name)) continue;
        due = now + kRenewCheckMs;
        if (!hasVerifiedClaude(paths_.accounts + "/" + slot.name, slot.email)) {
            renewAsked_.take(slot.name);
            continue;
        }
        std::vector<std::string> args = {"renew", "--account-dir", paths_.accounts + "/" + slot.name, "--email",
                                         slot.email, "--claude", authClaude_};
        if (use.busy) args.push_back("--busy");
        if (askedNow) {
            args.push_back("--now");
            renewAsked_.take(slot.name);
        }
        const nexus::Command command{verifiedHelper_, args, "Claude login renewal"};
        renewing_ = slot.name;
        renewingNow_ = askedNow;
        renewingStore_ = verifiedStoreDigest(paths_.accounts + "/" + slot.name);
        // The helper bounds its own connect and exchange (40 s); the limit is above them, never their cut.
        pendingRenew_ = std::async(std::launch::async, [command] { return runCommand(command, 120); });
        return;
    }
}

// Every part that holds a timer gets the limits in use now. Called once its part exists and whenever they change.
void Server::pushLimits() {
    const policy::ServerLimits& l = limits_.current();
    limitsPushed_ = limits_.generation();
    if (drivers_) drivers_->setLimits(l);
    if (hub_) hub_->setSignInDeadlineMs(l.signInDeadlineMs);
    if (signIns_) signIns_->setTiming(l.signInKillGraceMs, l.signInHelperMs, l.signInReplayMs);
    if (probes_) probes_->setDeadline(l.probeMs);
    book_.notReadyRecheckMs = l.notReadyRecheckMs;
    book_.readyRecheckMs = l.readyRecheckMs;
    if (bus_) {
        using ms = std::chrono::milliseconds;
        bus_->listeners.setTiming(ms(l.busRetryMs), ms(l.busRefusedRetryCapMs), ms(l.busDeliveryTimeoutMs),
                                  ms(l.busReleaseWaitMs));
    }
}

void Server::refreshLimits() {
    limits_.get(static_cast<std::uint64_t>(nowMs()));
    if (limits_.generation() != limitsPushed_) pushLimits();
}

void Server::refreshUiBundle() {
    const std::uint64_t now = static_cast<std::uint64_t>(nowMs());
    if (!uiBundle_ || now < nextUiBundleMs_) return;
    nextUiBundleMs_ = now + 1000;
    std::string why;
    const bool changed = uiBundle_->refresh(&why);
    if (!why.empty()) std::fprintf(stderr, "nexus-server: client UI bundle: %s\n", why.c_str());
    if (!changed) return;
    if (uiBundle_->bundle()) {
        std::fprintf(stderr, "nexus-server: client UI bundle %s, for every window that takes it\n",
            uiBundle_->stamp().c_str());
    } else {
        std::fprintf(stderr, "nexus-server: no client UI bundle applied on this machine; the windows keep their own\n");
    }
    for (Link& l : links_) l.link->setState(stateOf(l));
}

std::string Server::beginUi(sync::SessionId session, pid_t pid, std::uint64_t window, const std::string& ai,
                            const driver::House& h) {
    const auto t = static_cast<std::time_t>(wallMs() / 1000);
    std::tm utc{};
    gmtime_r(&t, &utc);
    char time[32];
    std::strftime(time, sizeof time, "%Y-%m-%dT%H:%M:%SZ", &utc);
    for (Link& link : links_) {
        if (link.id != window) continue;
        if (!link.takesCalls) return "The requesting window does not support preference calls.";
        std::string request;
        std::optional<ClientPromotion> promotion;
        if (h.verb == "promote") {
            if (!link.takesTemplate) return "The requesting window does not take client templates.";
            auto step = promotion.emplace().start(h.who, h.key, h.value);
            if (!step.error.empty()) return step.error;
            request = std::move(step.request);
        } else if (auto why = uiRequest(ai, h, time, &request); !why.empty()) return why;
        if (request.size() > sync::kMaxClientCallBytes) return "Window preference request exceeds 128 KiB.";
        if (!link.call.begin(nextCall_++, nowMs(), std::move(request), {session, pid, h.turn, h.nonce}))
            return "A preference request is already pending for this window. Wait for its answer.";
        link.call.promotion = std::move(promotion);
        callChanged_ = true;
        return {};
    }
    return "No single connected window opened this turn. Send a fresh prompt from the window to change.";
}

void Server::endUi(Link& link, const std::string& answer, const std::string& error) {
    if (!link.call.id) return;
    const auto target = link.call.target;
    auto promotion = std::move(link.call.promotion);
    link.call = {};
    const auto where = link.client.empty() ? "the requesting client" : link.client;
    if (promotion) {
        const auto publish = [&](const std::string& config, std::string& stamp, std::string& why) {
            // The source turn may have stopped, or another window may have steered it while export ran.
            if (!drivers_->ownsPromotion(target.session, target.pid, target.turn, link.id)) {
                why = "The requesting window no longer owns the current turn.";
                return false;
            }
            return setTemplate(dirNow(""), config, stamp, why);
        };
        auto step = error.empty() ? promotion->reply(answer, publish) : promotion->lost();
        if (!step.request.empty()) {
            // Carry the receipt only to the source. The fresh number prevents an old export being taken as an ack.
            if (step.request.size() <= sync::kMaxClientCallBytes &&
                link.call.begin(nextCall_++, nowMs(), std::move(step.request), target)) {
                link.call.promotion = std::move(promotion);
                callChanged_ = true;
                return;
            }
            step = promotion->lost();
        }
        if (!step.receipt.empty()) step.receipt = where + ". " + step.receipt;
        drivers_->finishUi(target.session, target.pid, target.turn, {target.nonce, step.receipt, step.error});
        return;
    }
    const auto result = error.empty() ? uiAnswer(target.nonce, where, answer)
                                      : driver::BusResult{target.nonce, {}, error};
    drivers_->finishUi(target.session, target.pid, target.turn, result);
}

// models/UiBundle.tla Connect and Deploy: the hub's state for the link's window, with the server's client UI bundle
// when the link carries it.
sync::Sessions Server::stateOf(Link& l) {
    sync::Sessions state = hub_->stateFor(l.signIn, l.client);
    if (l.call.id) state.setClientCall(l.call.id, l.call.body);
    if (uiBundle_ && l.ui.carries(uiBundle_->stamp())) state.setUiBundle(uiBundle_->bundle());
    if (l.clientTemplate) state.setClientTemplate(l.clientTemplate);
    return state;
}

void Server::tick() {
    refreshLimits();
    refreshUiBundle();
    services_->tick(nowMs());
    link::freezeClock();
    std::string why;
    for (Link& s : links_) {
        if (!s.link->tick(&why))
            std::fprintf(stderr, "nexus-server: link %llu: %s\n", static_cast<unsigned long long>(s.id),
                why.c_str());
    }
    bool linksEnded = false;
    for (auto it = links_.begin(); it != links_.end();) {
        const bool ended = it->link->ended();
        const std::uint64_t silentMs = it->link->heardMsAgo();
        if (ended || (silentMs > link::kServerSilentMs && !it->link->waiting())) {
            if (ended) {
                std::fprintf(stderr, "nexus-server: link %llu ended by its client after %llu actions\n",
                    static_cast<unsigned long long>(it->id), static_cast<unsigned long long>(it->link->applied()));
            } else {
                // Its window is gone (link/mosh_link.h kServerSilentMs): the session, its key and its port go too.
                std::fprintf(stderr, "nexus-server: link %llu not heard for %llu s; dropped after %llu actions\n",
                    static_cast<unsigned long long>(it->id), static_cast<unsigned long long>(silentMs / 1000),
                    static_cast<unsigned long long>(it->link->applied()));
            }
            // The sign-ins its window held are let go of, for another window to take over; with none left that
            // can, signInWindowsChanged ends them and asks for a paste.
            hub_->signInWindowGone(it->signIn);
            hub_->windowGone(it->client);       // a window gone views nothing: its sessions are marked again
            endUi(*it, {}, "The window disconnected. Check the current settings before retrying.");
            it = links_.erase(it);
            linksEnded = true;
        } else {
            ++it;
        }
    }
    if (linksEnded) {
        hub_->signInWindowsChanged();   // only older windows left: a paste instead of a sign-in
        for (Link& s : links_) {
            s.link->setState(stateOf(s));
        }
    }
}

PassOrder::Outcome Server::wait(std::string* why) {
    (void)why;
    // A commit to the config repository asked for a push: it runs as a child the loop watches, never here.
    if (config_ && config_->pushWanted() && !config_->pushRunning()) {
        std::string pushWhy;
        if (!config_->pushStart(nowMs(), &pushWhy)) {
            std::fprintf(stderr, "nexus-server: config push: %s\n", pushWhy.c_str());
        }
    }
    const auto now = nowMs();
    // A refresh running is always finished, so it never stands between the server and its swap point
    // (SwapPoint::usageRunning); a new one starts only while the server is neither stopping, draining nor swapping.
    refreshSubscriptionUsage(!drain_.draining() && !stopping_ && swapTarget_.empty());
    serveUpdates(now);
    renewLogins(now, !drain_.draining() && !stopping_ && swapTarget_.empty());
    pass_.busRosterRefreshed = !drain_.draining() && now >= nextBusRefresh_;
    if (pass_.busRosterRefreshed) {
        bus_->refresh(dirNow("drivers"), hub_->accounts(), now, settings_.prefixedBusNames ? sprintBus_ : std::string());
        drivers_->setBusRoutes(settings_.busLauncher, settings_.prefixedBusNames, bus_->inboxes(),
                               bus_->lookupProblems());
        nextBusRefresh_ = now + kResolveMs;
    }
    pass_.fds = {pollfd{listen_, POLLIN, 0}};
    pass_.owner = {0};
    int waitMs = std::min(kMaxWaitMs, drivers_->waitMs(nowMs()));
    // A usage lookup in flight is looked at again soon, so its answer reaches the window when it lands.
    if (!usageLookups_.empty() || pendingRenew_.valid()) waitMs = std::min(waitMs, kUsagePollMs);
    if (updateRun_) waitMs = std::min(waitMs, kUsagePollMs);   // a harness step ending is seen soon
    // A swap target's read-back ending is seen soon, so the swap point it held back comes at once.
    if (swapCheck_.state() == SwapCheck::State::Running) waitMs = std::min(waitMs, kUsagePollMs);
    waitMs = std::min(waitMs, services_->waitMs(nowMs()));
    if (const std::optional<std::uint64_t> due = drain_.untilDeadline(static_cast<std::uint64_t>(nowMs()))) {
        waitMs = std::min(waitMs, static_cast<int>(std::min<std::uint64_t>(*due, static_cast<std::uint64_t>(kMaxWaitMs))));
    }
    if (const std::optional<std::uint64_t> due = hub_->secretWake()) {
        const std::uint64_t now = static_cast<std::uint64_t>(nowMs());
        waitMs = std::min(waitMs, *due > now ? static_cast<int>(std::min<std::uint64_t>(*due - now, kMaxWaitMs)) : 0);
    }
    if (config_ && config_->pushRunning()) {
        waitMs = std::min(waitMs, config_->pushWaitMs(nowMs()));
    }
    if (const std::optional<std::uint64_t> due = hub_->signInDeadline()) {
        const std::uint64_t now = static_cast<std::uint64_t>(nowMs());
        waitMs = std::min(waitMs, *due > now ? static_cast<int>(std::min<std::uint64_t>(*due - now, kMaxWaitMs)) : 0);
    }
    if (signIns_ && signIns_->waitMs() >= 0) {
        waitMs = std::min(waitMs, signIns_->waitMs());
    }
    for (std::size_t i = 0; i < links_.size(); ++i) {
        waitMs = std::min(waitMs, std::max(0, links_[i].link->waitMs()));
        for (int fd : links_[i].link->fds()) {
            pass_.fds.push_back(pollfd{fd, POLLIN, 0});
            pass_.owner.push_back(i);
        }
    }
    // The drivers' pipes last: serve() below looks at every driver, so their events need no owner.
    pass_.linkFds = pass_.fds.size();
    // The terminals' pseudoterminals: serve() reads every one without blocking, so they need no owner either.
    for (const pollfd& p : terminals_->fds())
        pass_.fds.push_back(p);
    if (const int termWait = terminals_->waitMs(); termWait >= 0)
        waitMs = std::min(waitMs, termWait);
    for (const pollfd& p : drivers_->fds())
        pass_.fds.push_back(p);
    if (!drain_.draining()) {
        for (const auto& p : bus_->listeners.fds()) pass_.fds.push_back(p);
        const int busWait = bus_->listeners.waitMs();
        if (busWait >= 0) waitMs = std::min(waitMs, busWait);
    }
    if (config_) {
        for (int fd : config_->pushFds()) {
            pass_.fds.push_back(pollfd{fd, POLLIN, 0});
        }
    }
    // Sign-in's processes, helper and replays: serve() below looks at all of them.
    if (signIns_) {
        for (const pollfd& p : signIns_->fds()) {
            pass_.fds.push_back(p);
        }
    }
    // Housekeeping's next look at free space, or its timer.
    if (!drain_.draining() && !stopping_) waitMs = std::min(waitMs, houseWaitMs());
    // The health check's probes, and its next look at what its checks look at.
    if (probes_ && !drain_.draining() && !stopping_) {
        for (const pollfd& p : probes_->fds()) pass_.fds.push_back(p);
        const int probeWait = probes_->waitMs(nowMs());
        if (probeWait >= 0) waitMs = std::min(waitMs, probeWait);
        const Millis scanAt = nextHealthScan_;
        const Millis at = nowMs();
        waitMs = std::min(waitMs, scanAt > at ? static_cast<int>(std::min<Millis>(scanAt - at, kMaxWaitMs)) : 0);
    }
    if (::poll(pass_.fds.data(), static_cast<nfds_t>(pass_.fds.size()), waitMs) < 0 && errno != EINTR) {
        std::fprintf(stderr, "nexus-server: %s\n", errnoText("poll").c_str());
        return PassOrder::Outcome::Stopped;
    }
    link::freezeClock();
    std::string pushed;
    if (config_ && config_->pushServe(nowMs(), &pushed)) {
        std::fprintf(stderr, "nexus-server: config push: %s\n", pushed.c_str());
    }
    return PassOrder::Outcome::Ok;
}

// One batch per pass (group commit): every step this pass makes, from the drivers and from every window's actions, is
// applied and appended, then made durable by one flush. Nothing of the batch leaves the server before that flush has
// returned: no driver is told anything (Drivers::hold), no state is set on a link, and no link ticks (mosh's
// acknowledgement of a window's actions goes out on its next tick).
PassOrder::Outcome Server::hold(bool holdDrivers, std::string* why) {
    if (!holdDrivers) {
        *why = "an unheld pass is the trace binding's fault, never the server's";
        return PassOrder::Outcome::Failed;
    }
    store_.beginBatch();
    drivers_->hold();
    return PassOrder::Outcome::Ok;
}

PassOrder::Outcome Server::apply(std::string* why) {
    bool changed = pass_.busRosterRefreshed && hub_->setBusSenders(bus_->knownSenders());
    // A usage lookup that ended (wait), and the reset times that have arrived: an "Out of credits" bubble shown from
    // what is known of an account comes or goes with them (sync/credit_checks.h).
    if (std::exchange(usageChanged_, false)) changed = true;
    if (hub_->creditsTick()) changed = true;
    for (Link& link : links_) {
        if (link.call.expired(nowMs())) {
            endUi(link, {}, "Window preference reply timed out. Check the current settings before retrying.");
            changed = true;
        }
    }
    if (!drivers_->serve(nowMs(), &changed)) {
        *why = "the store failed; stopping without acknowledging the actions since";
        return PassOrder::Outcome::Failed;
    }
    if (!drain_.draining() && !stopping_ && bus_->listeners.serve([this](const std::string& recipient,
                                                                         const BusMessage& message) {
        return bus_->receive(*hub_, recipient, message);
    })) changed = true;
    // A secret request past its deadline is refused (timeout), and a held value whose time has come is written again
    // (docs/secrets.md: a value that arrived is never dropped while the server runs), in this pass's batch like any
    // step. nexus's own ask whose paste was refused malformed is asked again.
    if (const std::optional<std::uint64_t> due = hub_->secretDeadline();
            due && *due <= static_cast<std::uint64_t>(nowMs())) {
        hub_->expireSecrets();
        changed = true;
    }
    if (const std::optional<std::uint64_t> due = hub_->secretRetryAt();
            due && *due <= static_cast<std::uint64_t>(nowMs())) {
        hub_->retrySecrets();
        changed = true;
    }
    if (hub_->reaskPending() && hub_->reaskSecrets()) {
        changed = true;
    }
    // Sign-in: the processes' URLs, tokens and ends, the helper's lines, the replays; and the flows past their
    // deadline. A token goes straight into the one-chance store in this pass's batch.
    if (signIns_ && signIns_->serve()) {
        changed = true;
    }
    if (const std::optional<std::uint64_t> due = hub_->signInDeadline();
            due && *due <= static_cast<std::uint64_t>(nowMs())) {
        hub_->expireSignIns();
        changed = true;
    }
    // The stored logins' ends: notices ahead of one that cannot be renewed, and a new one asked for on its day.
    if (nowMs() >= nextLoginCheck_) {
        checkLogins();
        nextLoginCheck_ = nowMs() + limits_.current().loginCheckMs;
        changed = true;
    }
    for (const sync::SessionId id : std::exchange(controlStops_, {})) {
        sync::Action stop;
        stop.kind = sync::ActionKind::Stop;
        stop.session = id;
        std::string refused;
        hub_->apply(stop, &refused, std::string());
        changed = true;
        if (!refused.empty())
            std::fprintf(stderr, "nexus-server: stop-turn: %s\n", refused.c_str());
        if (hub_->failed()) {
            *why = "the store failed; stopping without acknowledging the actions since";
            return PassOrder::Outcome::Failed;
        }
    }
    // The terminals' shells: their output into their screens, their input that waited, their ends.
    bool terminalsChanged = terminals_->serve();
    std::string linkWhy;
    for (std::size_t k = 1; k < pass_.linkFds; ++k) {
        if (!(pass_.fds[k].revents & POLLIN))
            continue;
        Link& s = links_[pass_.owner[k]];
        if (!s.link->receive(&linkWhy)) {
            std::fprintf(stderr, "nexus-server: link %llu: %s\n", static_cast<unsigned long long>(s.id),
                linkWhy.c_str());
            continue;
        }
        std::string problem;
        // Each action is durable (with the client's counter), by the flush below, before the next tick can
        // acknowledge it.
        for (const sync::Action& a : s.link->take(&problem)) {
            std::string refused;
#ifdef NEXUS_LEAKY_SIGNIN_WITNESS
            // The test-only leaky build alone (nexus-server-leaky, CMakeLists.txt): the leak link_e2e_signin's
            // search of server.log must find. Never in nexus-server.
            if (a.kind == sync::ActionKind::SignInCallback) {
                std::fprintf(stderr, "nexus-server: leaky witness build: callback %s\n", a.secret.bytes().c_str());
            }
#endif
            // Keep just the numbered action counter. A late answer can only match the same live link and request.
            if (a.kind == sync::ActionKind::ClientReply) {
                if (!hub_->countAction(a, &refused, s.client)) break;
                if (s.call.matches(a.request)) {
                    if (a.text.size() <= sync::kMaxClientCallBytes)
                        endUi(s, a.text, {});
                    else
                        endUi(s, {}, "The window preference reply exceeds 128 KiB.");
                }
                changed = true;
                continue;
            }
            // A terminal's action goes to the terminals: counted first, in this pass's batch, so that one a window
            // sends again after a reconnect is skipped (the Applier), then applied. Its refusal names the terminal
            // and never holds its input (sync::describe).
            if (sync::isTerminal(a.kind)) {
                if (hub_->countAction(a, &refused, s.client)) {
                    refused = terminals_->apply(a, s.owner);
                    terminalsChanged = true;
                }
                changed = true;
                if (!refused.empty())
                    std::fprintf(stderr, "nexus-server: link %llu, %s: %s\n", static_cast<unsigned long long>(s.id),
                        sync::describe(a).c_str(), refused.c_str());
                if (hub_->failed())
                    break;
                continue;
            }
            // The claim token a window claims by names its link: that link's state carries the URLs it holds. An
            // opened, a callback or a pasted code counts only from the link that claimed by its token: no other window
            // speaks for a flow (sync::Hub::fromLink; models/SignInPaste.tla CodeOnlyFromHolder).
            const sync::Hub::LinkAction named = sync::Hub::fromLink(a, s.signIn);
            if (named.renamed) {
                hub_->signInWindowGone(s.signIn);
                s.signIn = named.token;
            }
            if (a.kind == sync::ActionKind::Send) drivers_->windowSend(a.session, s.id);
            hub_->apply(named.action, &refused, s.client);
            drivers_->windowSend(0, 0);
            changed = true;
            if (!refused.empty())
                std::fprintf(stderr, "nexus-server: link %llu, action %llu: %s\n",
                    static_cast<unsigned long long>(s.id), static_cast<unsigned long long>(a.num),
                    refused.c_str());
            if (hub_->failed())
                break;
        }
        if (!problem.empty())
            std::fprintf(stderr, "nexus-server: link %llu: %s\n", static_cast<unsigned long long>(s.id),
                problem.c_str());
        if (hub_->failed())
            break;
    }
    if (!drain_.draining() && !stopping_ && healthServe(nowMs())) changed = true;
    if (!drain_.draining() && !stopping_) houseServe();
    // Process explicit goal cancellation above before admitting reminders in this same pass.
    if (!hub_->failed() && !drain_.draining() && !stopping_ && hub_->serveGoals()) changed = true;
    // Nexus AIs' messages held for a recipient that could not take them go on once it can (Hub::deliverHeld).
    if (!hub_->failed() && !drain_.draining() && !stopping_ && hub_->deliverHeld()) changed = true;
    // /merge: each merge under way goes on as far as it can (Hub::serveMerges; docs/merge.md).
    if (!hub_->failed() && !drain_.draining() && !stopping_ && hub_->serveMerges()) changed = true;
    // What each AI is told of its friends without asking (Hub::serveFriendNotes; models/FriendPush.tla).
    if (!hub_->failed() && !drain_.draining() && !stopping_ && hub_->serveFriendNotes()) changed = true;
    if (!hub_->failed() && !drain_.draining() && !stopping_ && housePass(nowMs())) changed = true;
    if (terminalsChanged) {
        publishTerminals();
        changed = true;
    }
    if (hub_->failed()) {
        // What reached the disk is unknown: stop before acknowledging anything more. A restart reopens the store from
        // what is durable, and the windows reconnect.
        *why = "the store failed; stopping without acknowledging the actions since";
        return PassOrder::Outcome::Failed;
    }
    if (std::exchange(callChanged_, false)) changed = true;
    return changed ? PassOrder::Outcome::Changed : PassOrder::Outcome::Unchanged;
}

PassOrder::Outcome Server::flush(std::string* why) {
    std::string flushWhy;
    if (!store_.flush(&flushWhy)) {
        // The batch's flush failed: what reached the disk is unknown, so nothing of it is told to anyone.
        *why = "the store failed (" + flushWhy + "); stopping without acknowledging the actions since";
        return PassOrder::Outcome::Failed;
    }
    return PassOrder::Outcome::Ok;
}

void Server::release() {
    bus_->listeners.flushed();
    drivers_->release(nowMs());
}

void Server::state() {
    for (Link& s : links_) {
        s.link->setState(stateOf(s));
    }
}

int Server::run() {
    std::string why;
    // The swap (docs/builds.md, "The swap"): exec'd by the image before, this image reads and checks the record before
    // anything else (its version, every descriptor open and of its kind), and goes back to the binary it came from with
    // it when it cannot take it. Taken, its descriptors are close-on-exec again: no driver started from here on holds
    // the store's lock or another driver's pipe.
    if (paths_.swap >= 0) {
        if (!readSwapFile(paths_.swap, &adoptingText_, &why)) {
            return refuseSwap(why);
        }
        SwapRecord record;
        if (!decodeSwapRecord(adoptingText_, &record, &why) || !checkSwapDescriptors(record, &why) ||
            !closeOnExec(record.descriptors(), true, &why)) {
            return refuseSwap(why);
        }
        adopting_ = std::move(record);
    }
    if (!ensureHome(paths_, &why)) {
        if (adopting_) return refuseSwap(why);
        std::fprintf(stderr, "nexus-server: %s\n", why.c_str());
        return kFailedExit;
    }
    // The layout from before ~/.nexus/server is no longer moved: found, the server refuses before reading the config
    // or opening a store, rather than start empty beside it (server/home.h oldLayoutRefusal).
    if (!adopting_) {
        if (const std::string old = oldLayoutRefusal(paths_.top, paths_.dir); !old.empty()) {
            std::fprintf(stderr, "nexus-server: %s\n", old.c_str());
            return kFailedExit;
        }
    }
    if (!readConfig(paths_.config, &settings_, &why)) {
        if (adopting_) return refuseSwap(why);
        std::fprintf(stderr, "nexus-server: %s\n", why.c_str());
        return kFailedExit;
    }
    // The image swapped to holds the directory the image before held (its descriptor is close-on-exec again by now).
    dirFd_ = adopting_ && adopting_->dir >= 0 ? adopting_->dir : ::open(paths_.dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirFd_ < 0) {
        if (adopting_) return refuseSwap(errnoText("cannot open " + paths_.dir));
        std::fprintf(stderr, "nexus-server: %s\n", errnoText("cannot open " + paths_.dir).c_str());
        return kFailedExit;
    }
    // An applied bundle runs in place of the rules this build packages; one older than the build refused every
    // message after a deploy (docs/policy.md). Said once at the start, and by `status`; it never stops the start.
    if (const auto stale = policy::staleBundle("server", dirNow("policy.bundle.json")); !stale.empty()) {
        std::fprintf(stderr, "nexus-server: %s\n", stale.c_str());
    }
    // The start, in its order (server/start_order.h, models/store/StoreLock.tla), each step through take_step, the
    // dispatch the trace walk runs too: the socket asked, the store's lock and its replay (waiting, a bounded time,
    // while a writer holds the lock and no server answers), the socket bound, and only then the drivers restored. No
    // window is served before the loop, so no session is made on a state not yet read.
    const std::uint64_t heldWait = seams::heldWaitMs(kHeldWaitMs);   // shorter only in the test build (test_seams.h)
    StartOrder start(StartOrder::Fault::None, heldWait);
    std::string heldWhy;     // what the lock's holder is, from the last open that found it held
    bool said = false;
    Millis waitFrom = 0;     // when the wait began
    Millis saidAt = 0;       // when it was last said
    for (;;) {
        const StartOrder::Step step = take_step(start, *this, &why);
        if (step == StartOrder::Step::Open && start.next() == StartOrder::Step::Wait) {
            heldWhy = why;
            const Millis now = nowMs();
            if (!said) {
                std::fprintf(stderr, "nexus-server: %s, and no server on %s says it serves: waiting up to %llu ms "
                    "for it to let go (a server starting or stopping)\n", why.c_str(), paths_.socket.c_str(),
                    static_cast<unsigned long long>(heldWait));
                said = true;
                waitFrom = now;
                saidAt = now;
            } else if (now - saidAt >= kWaitProgressMs) {
                // A person watching sees the wait go on, a line a second, not one line and then silence.
                std::fprintf(stderr, "nexus-server: still waiting for the store's lock: %llu of %llu ms\n",
                    static_cast<unsigned long long>(now - waitFrom), static_cast<unsigned long long>(heldWait));
                saidAt = now;
            }
        }
        const StartOrder::Step at = start.next();
        if (at == StartOrder::Step::Serve) {
            break;
        }
        if (at == StartOrder::Step::Refused) {
            if (adopting_) return refuseSwap("another server answers on " + paths_.socket + ": " + why);
            // A live server answers: said in one line, and an exit a service does not restart.
            std::fprintf(stderr, "nexus-server: %s\n", why.c_str());
            if (listen_ >= 0) {
                close(listen_);
            }
            return kRefusedExit;
        }
        if (at == StartOrder::Step::Stuck) {
            if (adopting_) return refuseSwap(heldWhy);
            std::fprintf(stderr, "nexus-server: %s, and no server on %s said it serves in %llu ms: its holder is neither "
                "serving nor ending; find it (lsof %s) and stop it, then start the server again\n", heldWhy.c_str(),
                paths_.socket.c_str(), static_cast<unsigned long long>(heldWait), paths_.store.c_str());
            return kStuckExit;
        }
        if (at == StartOrder::Step::Failed) {
            if (adopting_) {
                if (listen_ >= 0) {
                    close(listen_);
                    listen_ = -1;
                    unlinkOwnSocket();
                }
                return refuseSwap(why);
            }
            std::fprintf(stderr, "nexus-server: %s\n", why.c_str());
            if (listen_ >= 0) {
                close(listen_);
                unlinkOwnSocket();
            }
            return kFailedExit;
        }
    }
    if (const std::optional<std::uint64_t> ms = seams::drainMs()) drain_ = Drain(*ms);   // the test build alone
    std::fprintf(stderr, "nexus-server: serving on %s\n", paths_.socket.c_str());
    if (adopting_) {
        // The point of no return: this image serves. Only now are the record's dropped entries ended (Drivers::adopt
        // touched none of them, so a refusal before here handed the record back whole), and the count is of the
        // drivers actually adopted.
        std::size_t drivers = 0;
        std::string droppedWhy;
        if (!drivers_->endDropped(static_cast<Millis>(nowMs()), &drivers, &droppedWhy))
            std::fprintf(stderr, "nexus-server: %s\n", droppedWhy.c_str());
        std::fprintf(stderr, "nexus-server: swapped from %s: %zu driver%s, %zu service%s adopted\n",
            adopting_->from.empty() ? "no placed build" : adopting_->from.c_str(), drivers, drivers == 1 ? "" : "s",
            adopting_->services.size(), adopting_->services.size() == 1 ? "" : "s");
        ::close(paths_.swap);
        // The store holds the lock on a copy of the descriptor handed across the exec (Fs::adopt_lock); the one handed,
        // kept until now so a refusal could hand the lock back, goes.
        ::close(adopting_->storeLock);
        adopting_.reset();
        adoptingText_.clear();
        if (paths_.swapBack) {
            // Exec'd back by an image that refused the record: this one drains, as the handover would have it
            // (docs/builds.md, "A swap refused").
            drain_.request(static_cast<std::uint64_t>(nowMs()));
            std::fprintf(stderr, "nexus-server: back from a swap the build swapped to refused: draining\n");
        }
    }
    int status = 0;
    bool drained = false;
    // A drain ends at a quiet point; work outlasting its deadline withdraws it, and nothing is cut (server/drain.h).
    auto quietNow = [this] {
        const DrainVerdict v = drain_.step(drivers_->busy(), static_cast<std::uint64_t>(nowMs()));
        if (v == DrainVerdict::Withdraw) {
            std::fprintf(stderr, "nexus-server: drain withdrawn: work was still running when its deadline passed (an "
                                 "open turn or a background agent), so this server serves on and cuts nothing; hand "
                                 "over again at a quiet point\n");
        }
        return v == DrainVerdict::Exit;
    };
    // While a swap is asked the server is not draining: it ends only by the swap (or its giving up).
    while (!stopping_ && !gStop) {
        if (swapTarget_.empty() && quietNow()) {
            drained = true;
            break;
        }
        // One pass of the loop, in its order (server/pass.h, models/LoopPass.tla), each step through take_pass_step,
        // the dispatch the trace walk runs too: the links' ticks, the poll, the batch held, its steps applied, its one
        // flush, the drivers released and the state staged for the next pass's tick.
        PassOrder pass;
        for (;;) {
            take_pass_step(pass, *this, &why);
            const PassOrder::Step at = pass.next();
            if (at == PassOrder::Step::Done || at == PassOrder::Step::Stopped || at == PassOrder::Step::Failed) {
                break;
            }
        }
        if (pass.next() == PassOrder::Step::Stopped) {
            break;
        }
        if (pass.next() == PassOrder::Step::Failed) {
            std::fprintf(stderr, "nexus-server: %s\n", why.c_str());
            status = 1;
            break;
        }
        // The control socket last: a new link may end an earlier one, and the links' fds above are by index.
        if (pass_.fds[0].revents & POLLIN) {
            const int fd = accept(listen_, nullptr, nullptr);
            if (fd >= 0) {
                fcntl(fd, F_SETFL, 0);
                // Each write of a reply waits at most kControlTimeoutMs for the caller to read, then fails: a caller
                // that stops reading costs the loop that long and no more (writeAll gives up at the first write that
                // cannot finish).
                const timeval sendLimit{kControlTimeoutMs / 1000, (kControlTimeoutMs % 1000) * 1000};
                setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &sendLimit, sizeof sendLimit);
                control(fd);
                close(fd);
            }
        }
        // The swap, at the end of the round (server/swap.h): exec'd at a swap point, or given up with a withdrawn drain.
        if (!swapTarget_.empty()) swapCheck_.look();
        if (!swapTarget_.empty() && swapCheck_.state() == SwapCheck::State::Damaged) {
            // Its read-back, off the loop, found the target not whole: given up, as a target that fails its check at
            // the swap point is, and this server drains (models/SwapPoint.tla ReadBackEnds, ExecOnlyWhole).
            std::fprintf(stderr, "nexus-server: the swap to build %s is given up: it did not read back whole (%s); "
                "this server serves on and drains, and nothing it runs has ended\n", swapTarget_.c_str(),
                swapCheck_.why().c_str());
            swapTarget_.clear();
            swapBinary_.clear();
            swapCheck_.clear();
            drain_.renew(static_cast<std::uint64_t>(nowMs()));
        }
        if (!swapTarget_.empty()) {
            const std::string notYet = swapPointRefusal(swapPoint());
            const std::uint64_t now = static_cast<std::uint64_t>(nowMs());
            switch (swapVerdict(true, now >= swapDeadline_, notYet.empty())) {
                case SwapVerdict::Swap:
                    swapNow();      // returns only when the exec failed: this image drains
                    break;
                case SwapVerdict::Abandon:
                    std::fprintf(stderr, "nexus-server: the swap to %s is given up: no swap point came before its "
                        "deadline (%s); this server drains instead\n", swapTarget_.c_str(), notYet.c_str());
                    swapTarget_.clear();
                    swapBinary_.clear();
                    swapCheck_.clear();
                    drain_.renew(now);
                    break;
                case SwapVerdict::Wait:
                case SwapVerdict::None:
                    break;
            }
        }
        if (swapTarget_.empty() && quietNow()) {
            drained = true;
            break;
        }
    }
    // The stop, in its order (models/store/StoreLock.tla Stop, EndDrivers, Exit): the control socket first, closed and
    // its file removed (only if it is still this server's), so that from now on no probe finds a server that is going
    // away and no window starts a session on it; then the drivers ended, whose last records are written under the
    // store's lock, still held; the lock last, when the process ends. A server started in between finds the lock held
    // and no socket, and waits for the lock (server/start_order.h Wait) rather than leave nothing serving.
    close(listen_);
    unlinkOwnSocket();
    // Every open secret request ends unanswered with the server (its asker ends with it), each logged.
    hub_->dropSecrets();
    // Every sign-in is dropped and its process ended.
    hub_->dropSignIns();
    signIns_.reset();
    // Every terminal's shell ends with the server: a window that links to the next run finds its terminals ended by
    // the restart (sync/terminal_state.h TerminalFate::Restarted).
    terminals_.reset();
    // A housekeeping run ends with the server that started it (houseEnd).
    houseEnd();
    // After the control socket closes, so no window sends a prompt to a driver being ended.
    if (!endDrivers() && status == 0) {
        std::fprintf(stderr, "nexus-server: the store failed while the drivers were ended; their turns are cut when "
            "the server next starts\n");
        status = 1;
    }
    // The bus hooks released and waited for before the services end: the bus's Redis may be one of them, and a hook
    // asked to release after its Redis has gone leaves its presence key for the next server's hook to wait out
    // (endBusThenServices, models/BusRelease.tla).
    if (bus_) endBusThenServices(bus_->listeners, [this] { services_->stop(); });
    else services_->stop();
    // On a clean stop or drain, each window is told the session ended (mosh's shutdown), so it makes a session with
    // the next server at once rather than after kQuietMs of silence (sync/redial.h). Skipped when the store failed: a
    // failed pass broke out before ticking its links so unflushed actions stay unacknowledged. Bounded: a window that
    // does not acknowledge within kLinkShutdownMs learns by the silence instead.
    const std::size_t told = status == 0 ? shutDownLinks() : 0;
    std::fprintf(stderr, "nexus-server: %s, %zu link%s open, %zu acknowledged its end\n",
        drained ? "drained" : handoverStop_ ? "stopped for a handover" : "stopped", links_.size(), links_.size() == 1 ? "" : "s", told);
    return status != 0 ? status : ((drained || handoverStop_) ? kDrainExit : 0);
}

// Starts `self serve --dir <dir>` as a server of its own: a new session (no terminal), standard input from /dev/null,
// standard output and error to the log, and no other file of this process open, so that ssh's channel closes when
// `new` exits.
bool startServer(const Paths& p, const std::string& self, pid_t* started, std::string* why) {
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&files, 1, p.log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
    posix_spawn_file_actions_adddup2(&files, 1, 2);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    // No other file of this process: on macOS by POSIX_SPAWN_CLOEXEC_DEFAULT, on Linux by glibc's addclosefrom_np.
#if defined(__APPLE__)
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID | POSIX_SPAWN_CLOEXEC_DEFAULT);
#else
    posix_spawn_file_actions_addclosefrom_np(&files, 3);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
#endif
    std::vector<std::string> args = serverCommand(self);
    args.insert(args.end(), {"serve", "--dir", p.dir});
    std::vector<char*> argv;
    for (std::string& a : args)
        argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int rc = posix_spawn(&pid, self.c_str(), &files, &attr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) {
        *why = "cannot start `" + self + " serve`: " + std::strerror(rc);
        return false;
    }
    *started = pid;
    return true;
}

// The request's reply line from the server on the socket, one try (`stop`, `config`).
bool askOnce(const Paths& p, const std::string& request, std::string* reply, std::string* why) {
    const int fd = connectControl(p.socket);
    if (fd < 0) {
        *why = errnoText("no server answers on " + p.socket);
        return false;
    }
    const bool ok = writeAll(fd, request + "\n") && readLine(fd, reply, kControlTimeoutMs * 2);
    close(fd);
    if (!ok) {
        *why = "the server on " + p.socket + " did not answer `" + request + "`; see " + p.log;
        return false;
    }
    return true;
}

// A service status response lists the children before the terminal OK or ERROR.
int printControlReport(const Paths& p, const std::string& request) {
    const int fd = connectControl(p.socket);
    if (fd < 0) {
        std::fprintf(stderr, "nexus-server: %s; start the server before requesting %s\n",
            errnoText("no server answers on " + p.socket).c_str(), request.c_str());
        return 1;
    }
    std::string line;
    bool complete = false;
    if (writeAll(fd, request + "\n")) {
        while (readLine(fd, &line, 30000)) {
            if (line == "OK" || line.starts_with("ERROR")) {
                complete = true;
                break;
            }
            std::puts(line.c_str());
        }
    }
    close(fd);
    if (complete && line == "OK") return 0;
    std::fprintf(stderr, "nexus-server: %s\n", complete ? line.c_str() : "the server did not finish its reply");
    return 1;
}

// The request's reply line from the running server, starting one (`self` serve) when none answers: for `new`. It waits
// on the outcomes a start reports (server/start_order.h), not a fixed time: a reply from a serving server; or the
// started server's exit, 0 when another said it serves (asked again), else its code and the log, said as they are. A
// connection closed unanswered is a server that has accepted `stop` (or ended): asked again, and once its socket goes a
// server is started, which waits for the store's lock. policy server_limits new_limit_ms (30 s) bounds it all, for a server neither serving nor
// exiting, as a last resort.
// The timers and limits as the server policy gives them now, for a command that runs apart from the server (`new`,
// `config sign-in`, the check after a reload): read once from the server's applied bundle, or the packaged rules. A policy
// that fails or is refused is said, and the built-in values (today's) are used: a command never waits on a bad edit.
policy::ServerLimits commandLimits(const Paths& p) {
    policy::Host host("server");
    std::string why;
    policy::ServerLimits limits;
    const std::string json = policy::serverLimitsJson(host, p.dir + "/policy.bundle.json", why);
    if (!why.empty() || !policy::parseServerLimits(json, limits, why)) {
        std::fprintf(stderr, "nexus-server: policy: %s; this command uses the built-in limits\n", why.c_str());
        return policy::ServerLimits{};
    }
    return limits;
}

bool ask(const Paths& p, const std::string& request, const std::string& self, std::string* reply, std::string* why) {
    if (self.empty()) {
        return askOnce(p, request, reply, why);
    }
    const std::uint64_t newLimitMs = commandLimits(p).newLimitMs;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(newLimitMs);
    pid_t child = -1;           // the server this `new` started and has not yet collected
    std::string last = "no server answered";
    for (;;) {
        const int fd = connectControl(p.socket);
        if (fd >= 0) {
            const bool ok = writeAll(fd, request + "\n") && readLine(fd, reply, kControlTimeoutMs * 2);
            close(fd);
            if (ok) {
                return true;
            }
            last = "the server on " + p.socket + " closed the request unanswered (stopping, or ended)";
        } else if (errno != ENOENT && errno != ECONNREFUSED) {
            *why = errnoText("no server answers on " + p.socket);
            return false;
        } else if (child < 0) {
            std::string dirWhy;
            if (!ensureHome(p, &dirWhy)) {
                *why = dirWhy;
                return false;
            }
            if (!startServer(p, self, &child, why)) {
                return false;
            }
            last = "the server started has not yet said it serves";
        }
        if (child >= 0) {
            int status = 0;
            const pid_t done = waitpid(child, &status, WNOHANG);
            if (done == child) {
                child = -1;
                const bool another = WIFEXITED(status) && WEXITSTATUS(status) == kRefusedExit;
                if (!another) {
                    *why = "the server started exited " + (WIFEXITED(status) ?
                        "with code " + std::to_string(WEXITSTATUS(status)) :
                        "on signal " + std::to_string(WTERMSIG(status))) + " without serving; see " + p.log;
                    return false;
                }
                last = "the server started found another serving, which then did not answer";
            }
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            *why = last + " within " + std::to_string(newLimitMs / 1000) + " s; see " + p.log;
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

} // namespace

bool paths(const std::string& dir, Paths* out, std::string* why) {
    // HOME is needed with --dir too: an AI's directory in the drivers file may start with ~, and a driver finds its
    // account under it.
    std::string defaultDir;
    if (!serverHome(std::getenv("HOME"), &out->home, &out->top, &defaultDir, why)) {
        return false;
    }
    std::string d = dir.empty() ? defaultDir : dir;
    while (d.size() > 1 && d.back() == '/') {
        d.pop_back();
    }
    if (d != defaultDir) {
        out->top.clear();
    }
    out->dir = d;
    out->config = d + "/config";
    out->socket = d + "/" + kSocketName;
    out->log = d + "/server.log";
    out->store = d + "/store";
    out->drivers = d + "/drivers";
    out->accounts = accountsDir(out->home);
    sockaddr_un addr;
    if (!socketAddress(out->socket, &addr)) {
        *why = out->socket + " is longer than a Unix socket's address holds (" + std::to_string(sizeof addr.sun_path - 1) +
            " bytes); give a shorter directory with --dir";
        return false;
    }
    return true;
}

int goBackFromSwap(const Paths& p, const std::string& why) {
    std::fprintf(stderr, "nexus-server: the swap record was refused: %s\n", why.c_str());
    if (p.swapBack) {
        std::fprintf(stderr, "nexus-server: this is the build swapped from, exec'd back, and it cannot take the record "
            "either: nothing is left to go back to, so it ends, and its drivers end with it as at a crash\n");
        return kFailedExit;
    }
    std::string text;
    std::string readWhy;
    std::string from;
    const std::string binary = readSwapFile(p.swap, &text, &readWhy) ? swapRecordBinary(text, &from) : std::string();
    if (binary.empty()) {
        std::fprintf(stderr, "nexus-server: the record names no binary to go back to%s: this image ends, and its "
            "drivers end with it as at a crash\n", readWhy.empty() ? "" : (" (" + readWhy + ")").c_str());
        return kFailedExit;
    }
    std::string backWhy;
    if (!swapBackBinary(p.dir, from, binary, &backWhy)) {
        std::fprintf(stderr, "nexus-server: the record's binary to go back to is refused: %s: this image ends, and its "
            "drivers end with it as at a crash\n", backWhy.c_str());
        return kFailedExit;
    }
    std::fprintf(stderr, "nexus-server: going back to %s, which adopts it all again and drains\n", binary.c_str());
    std::fflush(stderr);
    std::string execWhy;
    if (closeOnExec({p.swap}, false, &execWhy)) execSwap(swapArgv(binary, p.dir, p.swap, true), &execWhy);
    std::fprintf(stderr, "nexus-server: %s: this image ends, and its drivers end with it as at a crash\n",
        execWhy.c_str());
    return kFailedExit;
}

int serve(const Paths& p) {
    umask(077);
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa{};
    sa.sa_handler = onSignal;
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);
    Server server(p);
    return server.run();
}

int servicesCommand(const Paths& p, const std::vector<std::string>& args) {
    if (args.size() == 1 && args[0] == "check") {
        std::vector<ManagedService> rows;
        std::string why;
        if (!readServiceManifest(p.dir + "/services.json", rows, why)) {
            std::fprintf(stderr, "nexus-server: services: %s\n", why.c_str());
            return 1;
        }
        std::printf("%zu managed service%s\n", rows.size(), rows.size() == 1 ? "" : "s");
        return 0;
    }
    if (args.size() == 1 && (args[0] == "status" || args[0] == "reload")) {
        signal(SIGPIPE, SIG_IGN);
        return printControlReport(p, "services " + args[0]);
    }
    std::fprintf(stderr, "usage: nexus-server services check|reload|status [--dir DIR]\n");
    return 2;
}

bool validClientId(const std::string& id) {
    if (id.empty() || id.size() > 64)
        return false;
    for (char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
            c == '_';
        if (!ok)
            return false;
    }
    return true;
}

void readinessAfterApply(const Paths& p);

int home(const Paths& p, const std::vector<std::string>& args) {
    ServerSettings settings;
    std::string why;
    if (!readConfig(p.config, &settings, &why)) {
        std::fprintf(stderr, "nexus-server: home: %s\n", why.c_str());
        return 1;
    }
    return homeCommand(p, args, serverMachine(settings.machine, hostName()));
}

int config(const Paths& p, const std::vector<std::string>& args) {
    signal(SIGPIPE, SIG_IGN);
    ConfigRepo repo(p.dir + "/nexus-config");
    const std::string verb = args.empty() ? std::string() : args[0];
    auto fail = [](const std::string& why) {
        std::fprintf(stderr, "nexus-server: config: %s\n", why.c_str());
        return 1;
    };
    if (verb == "path" && args.size() == 1) {
        std::printf("%s\n%s\n%s\n", repo.dir().c_str(), repo.accountsPath().c_str(), repo.aisPath().c_str());
        return 0;
    }
    if (verb == "sign-in" && args.size() == 2) {
        // Asks the running server once a second until the account is signed in or cannot be: one line out, `signed
        // in` or `refused: <why>`, and nothing of the sign-in itself. An AI asks this; the person signs in in the
        // browser from nexus's window. It gives up a minute past a sign-in's deadline.
        const std::uint64_t signInMs = commandLimits(p).signInDeadlineMs;
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(signInMs) +
            std::chrono::minutes(1);
        for (;;) {
            const int fd = connectControl(p.socket);
            if (fd < 0) {
                std::printf("refused: no server answers on %s; `nexus-server new` starts it\n", p.socket.c_str());
                return 1;
            }
            std::string line;
            const bool asked = writeAll(fd, "config sign-in " + args[1] + "\n") && readLine(fd, &line, 30000);
            close(fd);
            if (!asked) {
                std::printf("refused: the server did not answer\n");
                return 1;
            }
            if (line == "OK signed in") {
                std::printf("signed in\n");
                return 0;
            }
            if (line.rfind("OK ", 0) != 0) {
                std::printf("refused: %s\n", line.rfind("ERROR ", 0) == 0 ? line.c_str() + 6 : line.c_str());
                return 1;
            }
            if (std::chrono::steady_clock::now() >= until) {
                std::printf("refused: %s was not signed in within %llu minutes\n", args[1].c_str(),
                    static_cast<unsigned long long>(signInMs / 60000 + 1));
                return 1;
            }
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }
    if (verb != "reload" && verb != "restore" && access((repo.dir() + "/.git").c_str(), F_OK) != 0) {
        return fail(repo.dir() + " is not made yet: nexus-server makes it when it starts (`nexus-server new` starts "
            "it); write accounts.json and ais.json there (docs/accounts.md), and the first start takes them");
    }
    if (verb == "check" && args.size() == 1) {
        accounts::Registry working;
        accounts::Registry head;
        std::vector<std::string> errors;
        if (!repo.working(&working, &errors)) {
            for (const std::string& e : errors) {
                std::printf("error: %s\n", e.c_str());
            }
            std::printf("ERROR %zu problem%s; nothing was changed\n", errors.size(), errors.size() == 1 ? "" : "s");
            return 1;
        }
        std::vector<std::string> headErrors;
        if (!repo.committed(&head, &headErrors, false)) {   // a check writes nothing, not even an upgrade
            head = accounts::Registry{};
        }
        const std::vector<std::string> lines = accounts::changes(head, working);
        for (const std::string& l : lines) {
            std::printf("would apply: %s\n", l.c_str());
        }
        std::printf("OK the files read and agree; %s\n", lines.empty() ? "they hold what the server last applied" :
            "`nexus-server config reload` applies them (sessions on accounts no longer linked move, and are told)");
        return 0;
    }
    if (verb == "history" && args.size() == 1) {
        std::vector<std::string> lines;
        std::string why;
        if (!repo.history(&lines, &why)) {
            return fail(why);
        }
        for (const std::string& l : lines) {
            std::printf("%s\n", l.c_str());
        }
        return 0;
    }
    if (verb == "remote" && args.size() <= 2) {
        std::string url;
        std::string why;
        if (args.size() == 1) {
            if (!repo.remote(&url, &why)) {
                return fail(why);
            }
            std::printf("%s\n", url.empty() ? "none" : url.c_str());
            return 0;
        }
        if (args[1] == "--clear") {
            return repo.clearRemote(&why) ? 0 : fail(why);
        }
        return repo.setRemote(args[1], &why) ? 0 : fail(why);
    }
    if ((verb == "reload" && args.size() == 1) || (verb == "restore" && args.size() == 2)) {
        const int fd = connectControl(p.socket);
        if (fd < 0) {
            return fail(errnoText("no server answers on " + p.socket) + "; `nexus-server new` starts it, and a "
                "server that starts applies what the repository's last commit holds");
        }
        const std::string request = verb == "reload" ? std::string("config reload") : "config restore " + args[1];
        if (!writeAll(fd, request + "\n")) {
            close(fd);
            return fail("the request could not be written to " + p.socket);
        }
        std::string line;
        int status = 1;
        while (readLine(fd, &line, 30000)) {
            if (line == "OK") {
                status = 0;
                break;
            }
            std::printf("%s\n", line.c_str());
            if (line.rfind("ERROR", 0) == 0) {
                break;
            }
        }
        close(fd);
        if (status == 0) readinessAfterApply(p);
        return status;
    }
    std::fprintf(stderr, "usage: nexus-server config path|check|reload|history [--dir DIR]\n"
                         "       nexus-server config restore <commit> [--dir DIR]\n"
                         "       nexus-server config remote [<url> | --clear] [--dir DIR]\n"
                         "       nexus-server config sign-in <account> [--dir DIR]\n"
                         "The accounts and AIs are DIR/nexus-config/accounts.json and ais.json\n"
                         "(docs/accounts.md)\n");
    return 2;
}

// This private SSH request returns only to its requesting window. The main
// server checks the live binding; its control socket never carries the value.
int vaultWindow(const Paths& p, const std::vector<std::string>& args, const std::string& self) {
    if ((args.size() != 4 && args.size() != 5) || self.empty() ||
        args[0].empty() || args[0].size() > 20 || args[0].find_first_not_of("0123456789") != std::string::npos ||
        !accounts::isName(args[1]) || !accounts::isName(args[2])) return 1;
    if (args.size() == 4 ? args[3] != "names" : (args[3] != "show" && args[3] != "set")) return 1;
    const int fd = connectControl(p.socket);
    if (fd < 0) return 1;
    std::string reply;
    const bool ok = writeAll(fd, "vault-scope " + args[0] + " " + args[1] + " " + args[2] + "\n") &&
        readLine(fd, &reply, kControlTimeoutMs) && reply == "OK";
    close(fd);
    if (!ok) return 1;
    const std::string bin = helperDirOf(self);
    if (bin.empty()) return 1;
    const std::string helper = bin + "/nexus-secrets";
    const char* key = args.size() == 5 ? args[4].c_str() : nullptr;
    execl(helper.c_str(), helper.c_str(), "popup", p.dir.c_str(), args[1].c_str(), args[2].c_str(),
          args[3].c_str(), key, static_cast<char*>(nullptr));
    return 1;
}

int historyCommand(const Paths& p, const std::vector<std::string>& args) {
    if (args.size() != 3 || std::any_of(args.begin(), args.end(), [](const auto& arg) {
            return arg.empty() || arg.size() > 20 || arg.find_first_not_of("0123456789") != arg.npos;
        })) return 1;
    const int fd = connectControl(p.socket);
    if (fd < 0) return 1;
    bool ok = writeAll(fd, "history-page " + args[0] + " " + args[1] + " " + args[2] + "\n");
    char buf[8192];
    ssize_t n = 0;
    std::size_t bytes = 0;
    while (ok && (n = read(fd, buf, sizeof buf)) > 0) {
        bytes += static_cast<std::size_t>(n);
        ok = bytes <= 1024 * 1024 && std::fwrite(buf, 1, static_cast<std::size_t>(n), stdout) == static_cast<std::size_t>(n);
    }
    close(fd);
    return ok && n == 0 && bytes ? 0 : 1;
}

int archivedCommand(const Paths& p, const std::vector<std::string>& args) {
    if (args.size() != 2 || !accounts::isName(args[0]) || args[1].empty() || args[1].size() > 20 ||
            args[1].find_first_not_of("0123456789") != std::string::npos)
        return 1;
    const int fd = connectControl(p.socket);
    if (fd < 0) return 1;
    bool ok = writeAll(fd, "archived-page " + args[0] + " " + args[1] + "\n");
    char buf[8192];
    ssize_t n = 0;
    std::size_t bytes = 0;
    while (ok && (n = read(fd, buf, sizeof buf)) > 0) {
        bytes += static_cast<std::size_t>(n);
        ok = bytes <= 1024 * 1024 && std::fwrite(buf, 1, static_cast<std::size_t>(n), stdout) == static_cast<std::size_t>(n);
    }
    close(fd);
    return ok && n == 0 && bytes ? 0 : 1;
}

// `nexus-server reply-image <session> <path>`, run by a window over ssh (link/client_port.h requestImage): the image a
// reply of that session names, its bytes alone on standard output, exit 0. Refused (server/reply_image.h), the reason
// on one line of standard error and exit 3; the window shows the reason where the image would be.
int replyImageCommand(const Paths& p, const std::vector<std::string>& args) {
    const auto refuse = [](const std::string& why) {
        std::string line = why.substr(0, 400);
        for (char& c : line) if (static_cast<unsigned char>(c) < 32) c = ' ';
        std::fprintf(stderr, "%s\n", line.c_str());
        return 3;
    };
    if (args.size() != 2 || args[0].empty() || args[0].size() > 20 ||
            args[0].find_first_not_of("0123456789") != std::string::npos) {
        std::fprintf(stderr, "usage: nexus-server reply-image <session> <absolute path> [--dir DIR]\n");
        return 2;
    }
    std::string why;
    if (!replyImagePathShape(args[1], &why)) return refuse(why);
    const int fd = connectControl(p.socket);
    if (fd < 0) return refuse("nexus-server is not running, so no image can be shown");
    std::string reply;
    if (writeAll(fd, "reply-image-scope " + args[0] + "\n")) {
        char buf[4096];
        ssize_t n = 0;
        while (reply.size() <= 256 * 1024 && (n = read(fd, buf, sizeof buf)) > 0) reply.append(buf, static_cast<std::size_t>(n));
    }
    close(fd);
    ImageScope scope;
    std::istringstream lines(reply);
    std::string line;
    bool ok = false, ended = false;
    while (std::getline(lines, line)) {
        if (line.starts_with("ERROR ")) return refuse(line.substr(6));
        if (line == "OK") ok = true;
        else if (ok && line.starts_with("root ")) scope.roots.push_back(line.substr(5));
        else if (ok && line.starts_with("deny ")) scope.denied.push_back(line.substr(5));
        else if (ok && line == "END") { ended = true; break; }
    }
    if (!ok || !ended) return refuse("nexus-server did not say where the session's images may come from");
    std::string bytes;
    ImageFacts facts;
    if (!readReplyImage(scope, args[1], &bytes, &facts, &why)) return refuse(why);
    return std::fwrite(bytes.data(), 1, bytes.size(), stdout) == bytes.size() && std::fflush(stdout) == 0 ? 0 : 1;
}

int storeCommand(const Paths& p, const std::vector<std::string>& args) {
    std::string forBuild;
    if (args.size() == 3 && args[0] == "check" && args[1] == "--for") {
        forBuild = args[2];
    } else if (args.size() != 1 || args[0] != "check") {
        std::fprintf(stderr, "usage: nexus-server store check [--for <build-hash>] [--dir DIR]\n"
                             "Reads DIR/store without changing it; --for checks whether placed build <build-hash>\n"
                             "can read DIR/store and DIR/nexus-config\n");
        return 2;
    }
    std::unique_ptr<store::Fs> fs = store::make_posix_fs();
    if (!forBuild.empty()) {
        if (!builds::isHash(forBuild)) {
            std::fprintf(stderr, "nexus-server: `%s` is not a build's hash (64 hex digits; `nexus-server builds list`)\n",
                         forBuild.c_str());
            return builds::kExitRefused;
        }
        builds::Manifest m;
        const store::Status ms = builds::checkBuild(p.dir + "/" + builds::kBuildsDir, forBuild, &m);
        if (ms.code() == store::Status::Code::NotFound) {
            std::fprintf(stderr, "nexus-server: build %s is not placed (`nexus-server builds list`)\n",
                         forBuild.c_str());
            return builds::kExitRefused;
        }
        if (!ms.is_ok()) {
            std::fprintf(stderr, "nexus-server: %s\n", ms.message().c_str());
            return 1;
        }
        builds::DiskFormats disk;
        const store::Status ds = builds::readDiskFormats(*fs, p.dir, &disk);
        if (!ds.is_ok()) {
            std::fprintf(stderr, "nexus-server: %s\n", ds.message().c_str());
            return 1;
        }
        const std::string ref = builds::diskFormatsRefusal(m.formats, forBuild, disk);
        if (!ref.empty()) {
            std::fprintf(stderr, "nexus-server: %s\n", ref.c_str());
            return builds::kExitRefused;
        }
        std::printf("OK store %s and config are readable by build %s (readers: store-record %u, store-snapshot %u, "
                    "config %u); nothing was changed\n",
                    p.store.c_str(), forBuild.c_str(), disk.storeRecordReader, disk.storeSnapshotReader,
                    disk.configVersion);
        return 0;
    }
    store::MemFs copy;
    std::unique_ptr<store::Store> s;
    store::OpenReport r;
    const store::Status st = store::Store::inspect(*fs, p.store, copy, s, &r);
    if (!st.is_ok()) {
        std::fprintf(stderr, "nexus-server: %s\n", st.message().c_str());
        return 1;
    }
    const std::string skippedText = r.skipped == 0 ? std::string() :
        ", " + std::to_string(r.skipped) + " later-format field" + (r.skipped == 1 ? "" : "s") + " skipped";
    if (r.from_snapshot) {
        std::fprintf(stderr, "nexus-server: store %s: DAMAGED: the log is damaged inside records its snapshot "
                     "already holds; nothing is lost: a server's open would keep the old log in a side file and "
                     "open from the snapshot (to record %llu)\n", p.store.c_str(),
                     static_cast<unsigned long long>(r.aside_last));
    } else if (r.aside_records > 0) {
        std::fprintf(stderr, "nexus-server: store %s: DAMAGED: the log holds %llu whole record%s (to record "
                     "%llu) past a damaged one; a server's open would keep the cut bytes in a side file and go on "
                     "from the records before the damage\n", p.store.c_str(),
                     static_cast<unsigned long long>(r.aside_records),
                     r.aside_records == 1 ? "" : "s", static_cast<unsigned long long>(r.aside_last));
    }
    std::printf("OK store %s: %s, %zu session%s, next session %llu, %llu record%s after the snapshot, %llu bytes of torn "
                "tail a server's open would cut%s; nothing was changed\n",
                p.store.c_str(), r.fresh ? "empty" : "read",
                s->sessions().size(), s->sessions().size() == 1 ? "" : "s",
                static_cast<unsigned long long>(s->next_session()), static_cast<unsigned long long>(r.records),
                r.records == 1 ? "" : "s", static_cast<unsigned long long>(r.cut_bytes), skippedText.c_str());
    return 0;
}

std::optional<std::int64_t> processStartUnixSeconds(pid_t pid) {
    if (pid <= 0) return std::nullopt;
#if defined(__APPLE__)
    proc_bsdinfo info{};
    if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof info) != static_cast<int>(sizeof info)) return std::nullopt;
    return static_cast<std::int64_t>(info.pbi_start_tvsec);
#else
    const long ticksPerSec = ::sysconf(_SC_CLK_TCK);
    if (ticksPerSec <= 0) return std::nullopt;
    std::int64_t bootTime = -1;
    {
        std::ifstream statIn("/proc/stat");
        std::string line;
        while (std::getline(statIn, line)) {
            if (line.rfind("btime ", 0) == 0) {
                std::int64_t v = 0;
                const char* p = line.c_str() + 6;
                const auto r = std::from_chars(p, line.data() + line.size(), v);
                if (r.ec == std::errc{} && r.ptr == line.data() + line.size()) bootTime = v;
                break;
            }
        }
    }
    if (bootTime < 0) return std::nullopt;
    const int fd = ::open(("/proc/" + std::to_string(pid) + "/stat").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return std::nullopt;
    char bytes[1024];
    const ssize_t n = ::read(fd, bytes, sizeof bytes);
    ::close(fd);
    if (n <= 0) return std::nullopt;
    std::string_view stat(bytes, static_cast<std::size_t>(n));
    const auto paren = stat.rfind(')');
    if (paren == std::string_view::npos) return std::nullopt;
    stat.remove_prefix(paren + 1);
    for (int field = 3; field <= 22; ++field) {
        while (!stat.empty() && stat.front() == ' ') stat.remove_prefix(1);
        const auto end = std::min(stat.find(' '), stat.size());
        if (field == 22) {
            std::uint64_t ticks = 0;
            const auto token = stat.substr(0, end);
            const auto r = std::from_chars(token.data(), token.data() + token.size(), ticks);
            if (r.ec != std::errc{} || r.ptr != token.data() + token.size()) return std::nullopt;
            return bootTime + static_cast<std::int64_t>(ticks / static_cast<std::uint64_t>(ticksPerSec));
        }
        stat.remove_prefix(end);
    }
    return std::nullopt;
#endif
}

bool housePidMatches(std::int64_t recordedStartedSec, std::int64_t procStartedSec) {
    if (recordedStartedSec <= 0 || procStartedSec <= 0) return false;
    const std::int64_t diff = recordedStartedSec > procStartedSec ? recordedStartedSec - procStartedSec
                                                                 : procStartedSec - recordedStartedSec;
    return diff <= 5;
}

std::string plistShortVersion(std::string_view xml) {
    constexpr std::string_view kKey = "<key>CFBundleShortVersionString</key>";
    const std::size_t key = xml.find(kKey);
    if (key == std::string_view::npos) return {};
    std::size_t at = key + kKey.size();
    while (at < xml.size() && (xml[at] == ' ' || xml[at] == '\t' || xml[at] == '\r' || xml[at] == '\n')) ++at;
    constexpr std::string_view kOpen = "<string>";
    if (xml.substr(at, kOpen.size()) != kOpen) return {};
    const std::size_t start = at + kOpen.size();
    const std::size_t close = xml.find("</string>", start);
    if (close == std::string_view::npos) return {};
    std::string value(xml.substr(start, close - start));
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t' || value.front() == '\r' || value.front() == '\n'))
        value.erase(value.begin());
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r' || value.back() == '\n'))
        value.pop_back();
    for (unsigned char c : value) {
        if (c < 0x20 || c == 0x7f || c == '<') return {};
    }
    return value;
}

std::string formatVersionReply(std::string_view serverVersion, const std::string& build,
    const std::string& commit, const std::vector<SwapClient>& activeLinks,
    const std::vector<SwapClient>& swappedLinks, const std::string& installedClientVersion) {
    std::string serverLine = "server: " + std::string(serverVersion.empty() ? std::string_view("unknown") : serverVersion) +
        " (build " + (build.empty() ? std::string("none") : build);
    if (!commit.empty()) serverLine += ", commit " + commit;
    serverLine += ")";
    const auto describe = [](const std::vector<SwapClient>& clients) {
        std::string out;
        for (const SwapClient& c : clients) {
            if (!out.empty()) out += ", ";
            out += c.version.empty() ? std::string("unknown (before 1.0.27)") : c.version;
            if (!c.id.empty()) out += " (" + c.id + ")";
        }
        return out;
    };
    std::string clientLine = "client: ";
    if (!activeLinks.empty()) {
        clientLine += describe(activeLinks);
    } else if (!swappedLinks.empty()) {
        clientLine += "none connected (last before swap: " + describe(swappedLinks) + ")";
    } else {
        clientLine += "none connected";
    }
    if (!installedClientVersion.empty()) {
        clientLine += "; installed Nexus.app " + installedClientVersion;
    }
    return serverLine + "\n" + clientLine;
}

sync::Hello helloOf(const Client& client) {
    return client.hasHello ? client.hello : sync::statedFormat(client.format);
}

std::string newRequest(const Client& client) {
    std::string request = client.id.empty() ? std::string("new") :
        "new " + client.id + " " + std::to_string(client.next);
    if (client.format != 0) {
        request += " format " + std::to_string(client.format);
    }
    if (client.hasHello) {
        request += " hello " + sync::helloText(client.hello);
    }
    if (!client.udp.empty()) {
        request += " udp " + client.udp;
    }
    return request;
}

bool parseNewRequest(const std::string& request, Client* out) {
    std::vector<std::string> words;
    std::size_t at = 0;
    while (at <= request.size()) {
        const std::size_t space = request.find(' ', at);
        const std::size_t end = space == std::string::npos ? request.size() : space;
        words.push_back(request.substr(at, end - at));
        at = end + 1;
    }
    Client c;
    std::uint64_t number = 0;
    if (words.size() >= 2 && words[words.size() - 2] == "udp") {
        if (!link::udpAddressUsable(words.back())) {
            return false;
        }
        c.udp = words.back();
        words.resize(words.size() - 2);
    }
    if (words.size() >= 2 && words[words.size() - 2] == "hello") {
        std::string why;
        if (!sync::readHello(words.back(), &c.hello, &why)) {
            return false;
        }
        c.hasHello = true;
        words.resize(words.size() - 2);
    }
    if (words.size() >= 2 && words[words.size() - 2] == "format") {
        if (!positive(words.back(), 9, &number)) {
            return false;
        }
        c.format = static_cast<std::uint32_t>(number);
        words.resize(words.size() - 2);
    }
    if (words.empty() || words[0] != "new" || (words.size() != 1 && words.size() != 3)) {
        return false;
    }
    if (words.size() == 3) {
        if (!validClientId(words[1]) || !positive(words[2], 19, &number)) {
            return false;
        }
        c.id = words[1];
        c.next = number;
    }
    *out = c;
    return true;
}

std::string formatRefusalReply(const Client& client, const sync::Hello& server) {
    const std::string why = sync::refusalOfWindow(helloOf(client), server);
    return why.empty() ? std::string() : "ERROR " + why;
}

int newSession(const Paths& p, const std::string& self, const Client& client) {
    umask(077);
    signal(SIGPIPE, SIG_IGN);
    std::string reply;
    std::string why;
    if (!ask(p, newRequest(client), self, &reply, &why)) {
        std::fprintf(stderr, "nexus-server: %s\n", why.c_str());
        return 1;
    }
    // A running server from before the address, or Hello, refuses a request that states one, and one from before
    // formats a request that states a format: ask it again without the address, then the Hello, then the format. Its line states what it speaks
    // (no format: format 1).
    Client unstated = client;
    while (reply.compare(0, 22, "ERROR unknown request;") == 0 &&
           (!unstated.udp.empty() || unstated.hasHello || unstated.format != 0)) {
        if (!unstated.udp.empty()) {
            unstated.udp.clear();
        } else if (unstated.hasHello) {
            unstated.hasHello = false;
        } else {
            unstated.format = 0;
        }
        if (!ask(p, newRequest(unstated), self, &reply, &why)) {
            std::fprintf(stderr, "nexus-server: %s\n", why.c_str());
            return 1;
        }
    }
    if (!link::parseConnect(reply, nullptr)) {
        // Not a CONNECT line, so it holds no key: say what the server said.
        std::fprintf(stderr, "nexus-server: %s\n", reply.compare(0, 6, "ERROR ") == 0 ? reply.c_str() + 6 :
            "the server's reply is not a CONNECT line");
        return 1;
    }
    std::printf("%s\n", reply.c_str());
    std::fflush(stdout);
    return 0;
}

int stop(const Paths& p) {
    signal(SIGPIPE, SIG_IGN);
    std::string reply;
    std::string why;
    if (!ask(p, "stop", std::string(), &reply, &why)) {
        std::fprintf(stderr, "nexus-server: %s\n", why.c_str());
        return 1;
    }
    if (reply != "OK") {
        std::fprintf(stderr, "nexus-server: the server answered `stop` with: %s\n", reply.c_str());
        return 1;
    }
    supervision::noteIntentionalStop(p.dir);
    // The server removes its socket as it ends: wait for that, so that a server started next does not find it.
    for (int i = 0; i < 250 && access(p.socket.c_str(), F_OK) == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return 0;
}

// `nexus-server stop-turn <session|ai>`: stops the session's current turn as Command-Escape does, through the server.
int stopTurn(const Paths& p, const std::vector<std::string>& args) {
    signal(SIGPIPE, SIG_IGN);
    if (args.size() != 1 || args[0].empty() || args[0].size() > 64 ||
            args[0].find_first_of(" \t\r\n") != std::string::npos) {
        std::fprintf(stderr, "usage: nexus-server stop-turn <session number|AI name> [--dir DIR]\n");
        return 2;
    }
    std::string reply;
    std::string why;
    if (!ask(p, "stop-turn " + args[0], std::string(), &reply, &why)) {
        std::fprintf(stderr, "nexus-server: %s\n", why.c_str());
        return 1;
    }
    if (!reply.starts_with("OK")) {
        std::fprintf(stderr, "nexus-server: %s\n", reply.starts_with("ERROR ") ? reply.substr(6).c_str() : reply.c_str());
        return 1;
    }
    std::printf("stop sent to %s; the server log says what it stopped\n", reply.substr(3).c_str());
    return 0;
}

int housekeep(const Paths& p, const std::vector<std::string>& args) {
    signal(SIGPIPE, SIG_IGN);
    const bool dryRun = args.size() == 1 && args[0] == "--dry-run";
    if (!args.empty() && !dryRun) {
        std::fprintf(stderr, "usage: nexus-server housekeep [--dry-run] [--dir DIR]\n"
            "  asks the running server to clean up now (docs/housekeeping.md) and prints what went; --dry-run removes "
            "nothing and says what would go\n");
        return 2;
    }
    std::string reply;
    std::string why;
    if (!ask(p, dryRun ? "housekeep dry-run" : "housekeep", std::string(), &reply, &why)) {
        std::fprintf(stderr, "nexus-server: %s; nothing was run (housekeeping runs in the server)\n", why.c_str());
        return 1;
    }
    if (!reply.starts_with("OK ")) {
        std::fprintf(stderr, "nexus-server: %s\n", reply.starts_with("ERROR ") ? reply.substr(6).c_str() : reply.c_str());
        return 1;
    }
    char* end = nullptr;
    const long pid = std::strtol(reply.c_str() + 3, &end, 10);
    std::printf("%s started (process %ld); waiting for it\n", dryRun ? "a dry run" : "a run", pid);
    std::fflush(stdout);
    // The run is the server's child: this process only watches it end, then reads what it wrote.
    while (pid > 0 && ::kill(static_cast<pid_t>(pid), 0) == 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    return housekeeping::statusMain(p.dir);
}

// `nexus-server stale`: the drivers adopted from an older build by a swap that still run, and why each is kept (a turn
// open, child agents, a harness whose driver does not report all its work, the AI's retire_at_idle false).
int stale(const Paths& p) {
    signal(SIGPIPE, SIG_IGN);
    std::string reply;
    std::string why;
    if (!ask(p, "stale", std::string(), &reply, &why)) {
        std::fprintf(stderr, "nexus-server: %s\n", why.c_str());
        return 1;
    }
    if (reply != "OK" && !reply.starts_with("OK\t")) {
        std::fprintf(stderr, "nexus-server: the server answered `stale` with: %s (a server built before the verb "
                             "cannot list them)\n", reply.c_str());
        return 1;
    }
    if (reply == "OK") {
        std::printf("no driver from an older build runs\n");
        return 0;
    }
    for (std::size_t at = 3; at <= reply.size();) {
        const std::size_t tab = std::min(reply.find('\t', at), reply.size());
        std::printf("%s\n", reply.substr(at, tab - at).c_str());
        at = tab + 1;
    }
    return 0;
}

int drain(const Paths& p) {
    signal(SIGPIPE, SIG_IGN);
    std::string reply;
    std::string why;
    if (!ask(p, "drain", std::string(), &reply, &why)) {
        std::fprintf(stderr, "nexus-server: %s\n", why.c_str());
        return 1;
    }
    if (reply != "OK") {
        std::fprintf(stderr, "nexus-server: the server answered `drain` with: %s\n", reply.c_str());
        return 1;
    }
    return 0;
}

namespace {

// A control request whose reply is lines up to `END` (or one `OK` or `ERROR` line): all of it, or false with why.
bool askLines(const Paths& p, const std::string& request, std::string* reply, std::string* why) {
    const int fd = connectControl(p.socket);
    if (fd < 0) {
        *why = errnoText("no server answers on " + p.socket);
        return false;
    }
    reply->clear();
    bool done = false;
    if (writeAll(fd, request + "\n")) {
        std::string line;
        while (readLine(fd, &line, kControlTimeoutMs * 2)) {
            *reply += line + "\n";
            if (line == "END" || line == "OK" || line.rfind("ERROR", 0) == 0) {
                done = true;
                break;
            }
        }
    }
    close(fd);
    if (!done) {
        *why = "the server on " + p.socket + " did not finish its answer to `" + request + "`; see " + p.log;
        return false;
    }
    return true;
}

// Where a check run in this process reads (server/ai_check.h CheckPlace): the server directory's paths.
health::CheckPlace checkPlace(const Paths& p) {
    return health::CheckPlace{p.dir, p.home, p.drivers, p.accounts};
}

// What a check run in this process reads, not the server: the config here, the rest by health::readCheckFiles, with
// the drivers file's text `drivers`. False with why when they do not read; `registry` holds what the result points at.
bool checkFilesOf(const Paths& p, const std::string& drivers, accounts::Registry* registry, health::CheckFiles* out,
                  std::string* why) {
    ServerSettings settings;
    return readConfig(p.config, &settings, why) &&
           health::readCheckFiles(checkPlace(p), settings, drivers, registry, out, why);
}

// The rows of a check run in this process, not in the server, of this program's own build: the files as they are (the
// drivers file's text in `drivers`) and (unless `startNothing`) each AI's driver started with --check, and with
// --check-provider when `deep`. A verified Claude account's driver is given the helper beside `self`, held to the
// digest compiled into this program: the program's own build, so its own helper (helperOfThisBuild).
std::vector<health::Row> checkWith(const Paths& p, const std::string& drivers, const std::string& self, bool startNothing,
                                   bool deep, std::string* why) {
    accounts::Registry registry;
    health::CheckFiles files;
    if (!checkFilesOf(p, drivers, &registry, &files, why)) return {};
    health::Helper helper;
    if (!self.empty()) helper = helperOfThisBuild(store::dir_of(self));
    return health::runCheck(files, self, helper, startNothing, deep);
}

std::string fileText(const std::string& path) {
    std::ifstream in(path);
    std::ostringstream all;
    all << in.rdbuf();
    return all.str();
}

std::vector<health::Row> checkHere(const Paths& p, const std::string& self, bool startNothing, std::string* why) {
    return checkWith(p, fileText(p.drivers), self, startNothing, true, why);
}

} // namespace

bool canaryReadiness(const Paths& p, const std::string& build, std::vector<install::AIReady>* ais, std::string* why) {
    // The build's own drivers and its own helper, held to its own manifest (server/ai_check.h canaryAt, tested whole by
    // install_canary_functional): never this program's digest, another build's whenever the program running the install
    // is not `build` (the studio, 2026-12-08).
    ServerSettings settings;
    ais->clear();
    return readConfig(p.config, &settings, why) && health::canaryAt(checkPlace(p), settings, build, ais, why);
}

namespace {

// The install canary's check (PR #588) for one harness's AIs, as the drivers file runs them now: before the install
// the version before, after it the version tried. Never as far as the provider.
bool harnessCanary(const Paths& p, const std::string& name, std::vector<harness::Ready>* ais, std::string* why) {
    ais->clear();
    why->clear();
    const std::vector<health::Row> rows = checkWith(p, fileText(p.drivers), p.self, false, false, why);
    if (!why->empty()) return false;
    for (const health::Row& r : rows) {
        if (r.harness == name) ais->push_back(harness::Ready{r.name, r.state == "ready", r.reason});
    }
    return true;
}

// A wall-clock time in milliseconds as local time, `2026-12-01 17:20`; "never" for none.
std::string localTime(const std::string& ms) {
    long long v = 0;
    const auto parsed = std::from_chars(ms.data(), ms.data() + ms.size(), v);
    if (ms.empty() || parsed.ec != std::errc()) return "never";
    const std::time_t t = static_cast<std::time_t>(v / 1000);
    std::tm tm{};
    char out[32];
    if (::localtime_r(&t, &tm) == nullptr || std::strftime(out, sizeof out, "%Y-%m-%d %H:%M", &tm) == 0) return ms;
    return out;
}

} // namespace

int harnesses(const Paths& p) {
    signal(SIGPIPE, SIG_IGN);
    std::string reply;
    std::string why;
    if (!askLines(p, "harnesses", &reply, &why)) {
        std::fprintf(stderr, "nexus-server: %s\n", why.c_str());
        return 1;
    }
    if (!reply.starts_with("HARNESSES\n")) {
        std::fprintf(stderr, "nexus-server: the server answered `harnesses` with: %s(a server built before the verb "
                             "keeps no harness up to date)\n", reply.c_str());
        return 1;
    }
    std::istringstream in(reply.substr(10));
    std::string line;
    bool any = false;
    while (std::getline(in, line) && line != "END") {
        std::vector<std::string> f;
        std::size_t at = 0;
        while (true) {
            const std::size_t tab = line.find('\t', at);
            f.push_back(line.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
            if (tab == std::string::npos) break;
            at = tab + 1;
        }
        f.resize(9);
        any = true;
        std::printf("%s: %s, version %s\n", f[0].c_str(), f[1].empty() ? "(not found)" : f[1].c_str(),
                    f[2].empty() ? "(not read yet)" : f[2].c_str());
        std::printf("  state: %s\n", f[3].c_str());
        std::printf("  last checked: %s%s%s\n", localTime(f[4]).c_str(), f[5].empty() ? "" : ": ", f[5].c_str());
        if (!f[6].empty()) std::printf("  last update: %s: %s\n", localTime(f[7]).c_str(), f[6].c_str());
        if (!f[8].empty()) std::printf("  by hand: %s\n", f[8].c_str());
    }
    if (!any) std::printf("no AI uses a harness yet, or the server has not looked at them yet\n");
    return 0;
}

// After a reload or a restore applied: the server checked what changed at once (healthScan from configApply); its
// verdicts, once they have all come, are said here, so a change that leaves an AI unable to run is told right there,
// with why and the fix. Nothing from a server from before the check, which does not know the question.
void readinessAfterApply(const Paths& p) {
    std::string reply, why;
    std::vector<health::Row> rows;
    bool settled = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(commandLimits(p).probeMs + 5000);
    while (true) {
        if (!askLines(p, "check-ais", &reply, &why) || !health::parseRows(reply, &rows, &settled)) return;
        if (settled || std::chrono::steady_clock::now() >= deadline) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    bool allReady = true;
    for (const health::Row& r : rows) {
        if (r.state == "ready") {
            if (!r.reason.empty()) std::printf("ready: %s: %s\n", r.name.c_str(), r.reason.c_str());   // the admin's note
            continue;
        }
        allReady = false;
        std::printf("%s: %s%s%s\n", r.state.c_str(), r.name.c_str(), r.reason.empty() ? "" : ": ", r.reason.c_str());
        if (!r.fix.empty()) std::printf("  fix: %s\n", r.fix.c_str());
    }
    if (allReady && !rows.empty()) std::printf("ready: every AI (%zu)\n", rows.size());
    if (!settled) std::printf("some checks are still running: `nexus-server check-ais` shows them when done\n");
}

int checkAIs(const Paths& p, const std::vector<std::string>& args, const std::string& self) {
    signal(SIGPIPE, SIG_IGN);
    bool here = false;
    bool startNothing = false;
    for (const std::string& a : args) {
        if (a == "--here") {
            here = true;
        } else if (a == "--static") {
            here = startNothing = true;
        } else {
            std::fprintf(stderr, "usage: nexus-server check-ais [--here | --static] [--dir DIR]\n"
                "  asks the running server to check every AI now and prints each one's readiness; --here checks in "
                "this process instead (no server needed), --static only what can be checked without starting a "
                "driver; exit 0 when every AI is ready\n");
            return 2;
        }
    }
    std::vector<health::Row> rows;
    std::string why;
    std::string reply;
    bool asked = false;
    if (!here) {
        if (askLines(p, "check-ais recheck", &reply, &why) && reply == "OK\n") {
            asked = true;
            const auto deadline = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(commandLimits(p).probeMs + 2 * kResolveMs + 5000);
            bool settled = false;
            while (std::chrono::steady_clock::now() < deadline) {
                if (!askLines(p, "check-ais", &reply, &why) || !health::parseRows(reply, &rows, &settled)) {
                    std::fprintf(stderr, "nexus-server: %s\n", why.empty() ? reply.c_str() : why.c_str());
                    return 2;
                }
                if (settled) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
            }
            std::printf("checked by the running nexus-server%s\n", settled ? "" : " (some checks still running)");
        } else if (reply.rfind("ERROR", 0) == 0) {
            std::fprintf(stderr, "nexus-server: %s", reply.substr(6).c_str());
            return 2;
        } else {
            std::fprintf(stderr, "nexus-server: %s; checking from this process instead, whose access macOS privacy "
                "may judge differently from the server's\n", why.c_str());
        }
    }
    if (!asked) {
        why.clear();
        rows = checkHere(p, self, startNothing, &why);
        if (!why.empty()) {
            std::fprintf(stderr, "nexus-server: %s\n", why.c_str());
            return 2;
        }
        std::printf("checked from this process%s\n", startNothing ? ", starting nothing" : "");
    }
    std::fputs(health::table(rows).c_str(), stdout);
    // The primary conversation (the drivers file's `primary` line, docs/setup.md) is not one of the AIs above: say so,
    // so an empty table after `nexus server setup` does not read as nothing configured.
    {
        std::ifstream in(p.drivers);
        std::stringstream text;
        text << in.rdbuf();
        const DriverTable table = parseDriverTable(text.str(), p.home);
        if (table.primary)
            std::printf("primary conversation: %s (%s) on the account %s in %s, %s (not listed above: its sign-in "
                        "shows in %s; docs/accounts.md adds AIs)\n", table.primary->shownName().c_str(),
                        table.primary->harness.c_str(), table.primary->account.c_str(), table.primary->cwd.c_str(),
                        table.primary->admin ? "admin (primary-admin)" : "sandboxed", p.log.c_str());
    }
    const bool allReady = std::all_of(rows.begin(), rows.end(), [](const health::Row& r) { return r.state == "ready"; });
    return allReady ? 0 : 1;
}

int status(const Paths& p) {
    signal(SIGPIPE, SIG_IGN);
    const int fd = connectControl(p.socket);
    if (fd < 0) {
        std::fprintf(stderr, "nexus-server: %s\n", errnoText("no server answers on " + p.socket).c_str());
        return 1;
    }
    std::string first;
    std::string second;
    const bool ok = writeAll(fd, std::string(kStatusRequest) + "\n") && readLine(fd, &first, kStatusReplyMs);
    if (ok && first == kServingReply && !readLine(fd, &second, kStatusReplyMs)) {
        second = "build unknown (a server from before builds were placed)";
    }
    // A server that takes a swap says its process too (`pid <n>`), which stays the same across a swap; one from
    // before says only the two lines.
    std::string third;
    if (ok && first == kServingReply && second.rfind("build unknown", 0) != 0) {
        readLine(fd, &third, kStatusReplyMs);
    }
    // And one from 2026-11-30 on, the names its AIs go by on the message bus.
    std::string fourth;
    if (!third.empty()) {
        readLine(fd, &fourth, kStatusReplyMs);
    }
    close(fd);
    if (!ok) {
        std::fprintf(stderr, "nexus-server: the server on %s did not answer `status`; see %s\n", p.socket.c_str(),
                     p.log.c_str());
        return 1;
    }
    std::printf("%s\n", first.c_str());
    if (!second.empty()) {
        std::printf("%s\n", second.c_str());
    }
    if (!third.empty()) {
        std::printf("%s\n", third.c_str());
    }
    if (!fourth.empty()) {
        std::printf("%s\n", fourth.c_str());
    }
    if (const auto stale = policy::staleBundle("server", p.dir + "/policy.bundle.json"); !stale.empty()) {
        std::fprintf(stderr, "nexus-server: %s\n", stale.c_str());
    }
    return first == kServingReply ? 0 : 1;
}

} // namespace nexus::server
