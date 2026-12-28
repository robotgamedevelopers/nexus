#include "login_run.h"

#include "json_peek.h"
#include "login_home.h"
#include "vendor_login.h"

#include "../drivers/spawn_posix.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <optional>

namespace nexus::app::signin {

namespace {

using Clock = std::chrono::steady_clock;

constexpr int kLookMs = 100;                    // how often the program is looked at when nothing wakes the run
constexpr std::uint64_t kPastePageHoldMs = 3000;    // Claude's address waits this long for the page printed beside it
constexpr std::uint64_t kPageLingerMs = 3000;   // the page stays this long to say how it ended
constexpr std::uint64_t kConnectionMs = 2000;
constexpr std::size_t kConnections = 8;
constexpr std::uint64_t kRedirectMs = 5000;
constexpr std::uint64_t kConfirmMs = 15000;     // muse_account.py check_grant
constexpr std::uint64_t kStatusMs = 45000;      // nexus-claude-auth run_cli
constexpr std::uint64_t kRetryMs[] = {100, 250, 500, 1000, 2000, 4000};     // enroll.py RETRY_DELAYS

std::uint64_t now_ms() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
}
std::uint64_t day_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::system_clock::now().time_since_epoch())
                                          .count());
}

void close_fd(int& fd) {
    if (fd >= 0) ::close(fd);
    fd = -1;
}

bool private_fd(int fd, bool nonblocking) {
    if (fd < 0 || ::fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) return false;
    if (!nonblocking) return true;
    const int flags = ::fcntl(fd, F_GETFL);
    return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

// `ours_reads`: the end kept here is the one that is read, and never waits; the other goes to a program, which may.
bool pipe_pair(int out[2], bool ours_reads) {
    return ::pipe(out) == 0 && private_fd(out[0], ours_reads) && private_fd(out[1], false);
}

// Starts `command` in `cwd` as the leader of a session and process group of its own, its three descriptors `in`, `out`
// and `err`. `terminal`: `in` is its terminal, whose end ends it (SIGHUP), a server that died too.
pid_t start(const LoginCommand& command, const std::string& cwd, int in, int out, int err, bool terminal) {
    std::vector<char*> argv;
    std::vector<char*> env;
    for (const std::string& a : command.argv) argv.push_back(const_cast<char*>(a.c_str()));
    for (const std::string& e : command.env) env.push_back(const_cast<char*>(e.c_str()));
    argv.push_back(nullptr);
    env.push_back(nullptr);
    if (argv.size() < 2 || command.argv.front().empty() || command.argv.front().front() != '/') {
        errno = EINVAL;
        return -1;
    }
    const int limit = drivers::posix_spawn_detail::open_fd_limit();
    std::vector<int> sorted(command.keep);
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
    if (!sorted.empty() && sorted.front() < 3) {
        errno = EBADF;
        return -1;
    }
    const int* const keep = sorted.data();
    const std::size_t kept = sorted.size();
    const pid_t pid = ::fork();
    if (pid != 0) return pid;
    // Only calls that are safe between fork and exec from here on.
    (void)::setsid();
    if (terminal) (void)::ioctl(in, TIOCSCTTY, 0);
    // `in`, `out` and `err` are above 2 (above_two), so none of these lands on another.
    if (::dup2(in, 0) < 0 || ::dup2(out, 1) < 0 || ::dup2(err, 2) < 0 || ::chdir(cwd.c_str()) != 0) ::_exit(126);
    drivers::posix_spawn_detail::close_unlisted(keep, kept, limit);
    for (std::size_t i = 0; i < kept; ++i) {
        if (::fcntl(keep[i], F_SETFD, 0) != 0) ::_exit(126);
    }
    for (int s = 1; s < NSIG; ++s) (void)::signal(s, SIG_DFL);
    sigset_t none;
    sigemptyset(&none);  // a macro on macOS: no scope before it
    (void)::sigprocmask(SIG_SETMASK, &none, nullptr);
    (void)::umask(077);
    ::execve(argv[0], argv.data(), env.data());
    ::_exit(127);
}

// Overwrites a buffer a value passed through; the compiler may not leave it out.
void wipe(char* p, std::size_t n) {
    volatile char* v = p;
    while (n-- > 0) *v++ = 0;
}

int above_two(int fd) {
    if (fd < 0 || fd > 2) return fd;
    const int up = ::fcntl(fd, F_DUPFD_CLOEXEC, 3);
    ::close(fd);
    return up;
}

// Whether the program `pid` leads has ended; it is not collected yet, so its number, and its group's, stay its own.
bool has_ended(pid_t pid) {
    siginfo_t info{};
    return ::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == pid;
}

// Ends the program and all it started, and collects it: its exit status, or -1 when a signal ended it.
int collect(pid_t pid) {
    (void)::kill(-pid, SIGKILL);
    (void)::kill(pid, SIGKILL);     // one that leads no group yet
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

// A program spoken to by lines, for the checks after a login: Muse's own server, `claude auth status`.
class Talk {
public:
    Talk(const LoginJob& job, const std::string& stage, std::uint64_t most_ms) : job_(job), until_(now_ms() + most_ms) {
        LoginCommand command;
        std::string why;
        int in[2] = {-1, -1}, out[2] = {-1, -1};
        if (!job.command(LoginJob::Step::Confirm, stage, std::string(), command, &why)) {
            if (job.says) job.says({LoginSaid::Kind::Log, {}, "the check of the login did not start: " + why});
            return;
        }
        int null = above_two(::open("/dev/null", O_WRONLY | O_CLOEXEC));
        if (null >= 0 && pipe_pair(in, false) && pipe_pair(out, true)) {
            for (int* fd : {&in[0], &in[1], &out[0], &out[1]}) *fd = above_two(*fd);
            pid_ = start(command, stage, in[0], out[1], null, false);
        }
        close_fd(null);
        close_fd(in[0]);
        close_fd(out[1]);
        in_ = in[1];
        out_ = out[0];
        heard_.reserve(kMost + 4096);
    }
    ~Talk() {
        close_fd(in_);
        if (pid_ > 0) (void)collect(pid_);
        close_fd(out_);
        wipeBytes(heard_);
    }
    Talk(const Talk&) = delete;
    Talk& operator=(const Talk&) = delete;

    bool started() const { return pid_ > 0; }
    bool say(const std::string& line) {
        const std::string text = line + "\n";     // under a pipe's buffer: it goes whole
        return in_ >= 0 && ::write(in_, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    }
    // The next whole line; false at its end, at the time's, or when the run is stopped.
    bool line(std::string& out) {
        for (;;) {
            if (const std::size_t nl = heard_.find('\n'); nl != std::string::npos) {
                out.assign(heard_, 0, nl);
                heard_.erase(0, nl + 1);
                return true;
            }
            if (!more()) return false;
        }
    }
    // All it prints until it ends, and its exit status; nothing past the time.
    std::optional<int> all(std::string& out) {
        close_fd(in_);
        while (more()) {
        }
        if (out_ >= 0) return std::nullopt;     // it has not closed its output: out of time, or too much
        while (!has_ended(pid_)) {
            if (over()) return std::nullopt;
            (void)::poll(nullptr, 0, 10);
        }
        out = heard_;
        const int status = collect(pid_);
        pid_ = -1;
        return status;
    }

private:
    static constexpr std::size_t kMost = 1024 * 1024;
    bool over() const { return now_ms() >= until_ || (job_.inbox && job_.inbox->stopped()); }
    bool more() {
        while (out_ >= 0 && !over() && heard_.size() < kMost) {
            pollfd p{out_, POLLIN, 0};
            if (::poll(&p, 1, kLookMs) <= 0) continue;
            char buf[4096];
            const ssize_t n = ::read(out_, buf, sizeof buf);
            if (n > 0) {
                heard_.append(buf, static_cast<std::size_t>(n));
                wipe(buf, sizeof buf);
                return true;
            }
            if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
            close_fd(out_);
        }
        return false;
    }
    const LoginJob& job_;
    std::uint64_t until_;
    pid_t pid_ = -1;
    int in_ = -1;
    int out_ = -1;
    std::string heard_;
};

// Muse's own word on the login in `stage` (muse_account.py check_grant, subscription_tier): signed in with a
// browser-linked account, and an active subscription.
LoginHome::Confirmed muse_confirms(const LoginJob& job, const std::string& stage) {
    using Confirmed = LoginHome::Confirmed;
    Talk talk(job, stage, kConfirmMs);
    if (!talk.started()) return Confirmed::Unreachable;
    int id = 0;
    std::string line;
    line.reserve(65536);
    // One request, and its result object in `line`; false when it is refused or never answered.
    const auto ask = [&](const std::string& method, const std::string& params, std::string_view& result) {
        const std::string number = std::to_string(++id);
        if (!talk.say("{\"jsonrpc\":\"2.0\",\"id\":" + number + ",\"method\":\"" + method + "\",\"params\":" + params + "}")) {
            return false;
        }
        while (talk.line(line)) {
            const auto doc = peek::document(line);
            const auto its = doc ? peek::member(*doc, "id") : std::nullopt;
            if (!its || *its != number || peek::member(*doc, "method")) continue;
            const auto r = peek::member(*doc, "result");
            result = r.value_or(std::string_view());
            return r.has_value();
        }
        return false;
    };
    std::string_view result;
    if (!ask("initialize", "{\"clientInfo\":{\"name\":\"nexus\",\"version\":\"1\"},\"capabilities\":{\"experimentalApi\":true}}",
             result) ||
        !talk.say("{\"jsonrpc\":\"2.0\",\"method\":\"initialized\",\"params\":{}}") || !ask("account/read", "{}", result)) {
        return Confirmed::Unreachable;
    }
    const auto state = peek::member(result, "state");
    if (peek::is_text(state, "loggedOut") || peek::is_text(state, "envKey") || peek::is_text(state, "apiKey")) {
        return Confirmed::No;
    }
    const auto required = peek::member(result, "credentialRequired");
    if (!peek::is_text(state, "accountLogin") || !required || *required != "true") return Confirmed::Unreachable;
    if (!ask("usage/refresh", "{}", result)) return Confirmed::Unreachable;
    const auto active = peek::member(result, "subscriptionActive");
    if (active && *active == "true") return Confirmed::Yes;
    return active && *active == "false" ? Confirmed::No : Confirmed::Unreachable;
}

bool write_script(const std::string& path, const std::string& text) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0700);
    if (fd < 0) return false;
    const bool ok = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    ::close(fd);
    return ok;
}

class Run {
public:
    explicit Run(const LoginJob& job) : job_(job), terminal_(job.provider, job.device) {}
    ~Run() {
        if (pid_ > 0) (void)collect(pid_);
        for (int* fd : {&master_, &slave_, &opened_, &listener_}) close_fd(*fd);
        for (Connection& c : connections_) drop(c);
        wipeBytes(out_);
        wipeBytes(address_);
    }

    LoginEnd go() {
        const bool claude = job_.how != LoginJob::How::Vendor;
        std::string why;
        LoginHome::Env env;
        env.now_ms = day_ms;
        env.accept = job_.accept;
        env.account = job_.account;
        if (job_.provider == "muse") {
            env.confirm = [this](const std::string& stage) { return muse_confirms(job_, stage); };
        }
        home_ = LoginHome::open(job_.home, job_.provider, std::move(env), &why);
        if (!home_) return ended(why);
        const int left = with_retries([this] { return home_->settle(); });
        if (left == login_status::kOk) {
            log("a sign-in cut short before had finished: it is kept");
            return LoginEnd{LoginEnd::Kind::SignedIn, {}, {}, {}};
        }
        if (left != login_status::kFailed) return ended("the account's home is not in order: " + home_->trouble());
        stage_ = home_->make_stage(&why);
        if (stage_.empty()) return ended(why);
        if (!furnish(claude)) return ended("the sign-in's directory was not made ready");
        if (uses_page() && !open_page()) return ended("the sign-in's page could not be served");
        // Codex's browser login starts when its page is opened, as in v1: its listener has one short life of its own.
        if (!(uses_page() && job_.provider == "codex" && !job_.device) && !start_vendor(&why)) return ended(why);
        const std::uint64_t until = now_ms() + job_.deadline_ms;
        while (!gone_) {
            look();
            if (visited_ && pid_ < 0 && !started_ && !start_vendor(&why)) return finish_page(ended(why));
            if (job_.inbox->stopped() || now_ms() >= until) stop_vendor();
            if (stopping_ && !started_) return ended("it was ended");
        }
        return finish_page(claude ? claude_end() : vendor_end());
    }

private:
    struct Connection {
        int fd = -1;
        std::string in;
        std::string out;
        std::size_t sent = 0;
        std::uint64_t until = 0;
    };

    static LoginEnd ended(std::string why) { return LoginEnd{LoginEnd::Kind::Ended, {}, {}, std::move(why)}; }
    static LoginEnd exited(int status) {
        return ended(status < 0 ? std::string("it ended on a signal") : "it exited " + std::to_string(status));
    }
    void log(const std::string& line) const { if (job_.says) job_.says({LoginSaid::Kind::Log, {}, line}); }
    void tell(LoginSaid::Kind kind, SecretValue value = {}) const { if (job_.says) job_.says({kind, std::move(value), {}}); }
    bool uses_page() const { return usesLocalSignInPage(job_.provider); }

    // Calls `once` until the disk lets it be done, the page served meanwhile.
    int with_retries(const std::function<int()>& once) {
        for (const std::uint64_t wait : kRetryMs) {
            const int out = once();
            if (out != LoginHome::kAgain || job_.inbox->stopped()) return out;
            (void)job_.inbox->take();       // no program is left to give anything to
            for (const std::uint64_t until = now_ms() + wait; now_ms() < until && !job_.inbox->stopped();) serve(until - now_ms());
        }
        return once();
    }

    // The stage's directories, and the programs that stand in for a browser: the vendor's program never opens one
    // itself, which would be on the server's screen. Claude's hands its address over by a pipe in the stage.
    bool furnish(bool claude) {
        std::vector<std::string> dirs{"tmp", "bin"};
        if (claude) dirs.push_back(".claude");
        else if (job_.provider == "codex") dirs.push_back(".codex");
        else if (job_.provider == "grok") dirs.insert(dirs.end(), {".grok", ".grok/tmp"});
        else if (job_.provider == "antigravity") dirs.push_back(".gemini");
        else if (job_.provider == "muse") dirs.push_back(".config");
        for (const std::string& d : dirs) {
            if (::mkdir((stage_ + "/" + d).c_str(), 0700) != 0) return false;
        }
        const std::string pipe = stage_ + "/bin/address";
        if (claude) {
            if (::mkfifo(pipe.c_str(), 0600) != 0) return false;
            opened_ = above_two(::open(pipe.c_str(), O_RDWR | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
            if (opened_ < 0) return false;
            wipe_address();
            // As if it were an empty Keychain, so that Claude keeps its login in its own directory (nexus-claude-auth).
            if (!write_script(stage_ + "/bin/security", "#!/bin/sh\ncase \"$1\" in\n"
                                                        "  find-generic-password|delete-generic-password) exit 44 ;;\n"
                                                        "  *) exit 1 ;;\nesac\n")) {
                return false;
            }
        }
        for (const char* name : {"open", "xdg-open", "sensible-browser", "wslview", "www-browser", "x-www-browser"}) {
            const std::string path = stage_ + "/bin/" + name;
            const bool made = claude ? write_script(path, "#!/bin/sh\nfor a; do case \"$a\" in https://*) printf '%s\\n' \"$a\" "
                                                              "> \"${0%/*}/address\"; exit 0 ;; esac; done\nexit 1\n")
                                     : ::symlink("/usr/bin/false", path.c_str()) == 0;
            if (!made) return false;
        }
        return true;
    }

    bool start_vendor(std::string* why) {
        const auto refuse = [&](const std::string& what) {
            *why = "its process did not start: " + what;
            return false;
        };
        started_ = true;
        // Kept from every program started meanwhile, from its first moment where the system can: what is printed here can
        // be a login. Its name is asked for in a buffer of this run's own: another may be opening one now.
#if defined(__linux__)
        master_ = above_two(::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC));
#else
        master_ = ::posix_openpt(O_RDWR | O_NOCTTY);
        if (master_ >= 0) (void)::fcntl(master_, F_SETFD, FD_CLOEXEC);
        master_ = above_two(master_);
#endif
        char name[128] = {};
        std::string terminal;
        if (master_ >= 0 && ::grantpt(master_) == 0 && ::unlockpt(master_) == 0 && ::ptsname_r(master_, name, sizeof name) == 0) {
            terminal = name;
        }
        if (!terminal.empty()) slave_ = above_two(::open(terminal.c_str(), O_RDWR | O_NOCTTY | O_CLOEXEC));
        if (slave_ < 0 || !private_fd(master_, true)) return refuse("no terminal");
        termios t{};
        if (::tcgetattr(slave_, &t) != 0) return refuse("no terminal");
        t.c_lflag &= ~static_cast<tcflag_t>(ECHO);      // a pasted code is never written back
        winsize size{};
        size.ws_row = 24;
        size.ws_col = job_.how == LoginJob::How::Vendor ? 512 : 4000;   // no address it prints is wrapped
        if (::tcsetattr(slave_, TCSANOW, &t) != 0 || ::ioctl(slave_, TIOCSWINSZ, &size) != 0) return refuse("no terminal");
        LoginCommand command;
        std::string refused;
        if (!job_.command(LoginJob::Step::SignIn, stage_, terminal, command, &refused)) return refuse(refused);
        pid_ = start(command, stage_, slave_, slave_, slave_, true);
        const int err = errno;
        close_fd(slave_);
        if (pid_ < 0) return refuse(std::strerror(err));
        return true;
    }

    void stop_vendor() {
        if (pid_ > 0 && !stopping_) {
            (void)::kill(-pid_, SIGTERM);
            kill_at_ = now_ms() + job_.kill_grace_ms;
        }
        stopping_ = true;
    }

    // One look at everything: what the program printed, whether it ended, what the person and the browser sent.
    void look() {
        serve(kLookMs);
        for (LoginInbox::Item& item : job_.inbox->take()) take(item);
        read_terminal();
        read_opened();
        write_code();
        release();
        if (pid_ <= 0) return;
        if (stopping_ && now_ms() >= kill_at_) (void)::kill(-pid_, SIGKILL);
        if (!has_ended(pid_)) return;
        read_terminal();
        exit_ = collect(pid_);
        pid_ = -1;
        read_terminal(kLastReads);
        read_opened();
        close_fd(master_);
        release();
        gone_ = true;
    }

    // What it printed since the last look, and no more than so much: one that prints without end is still looked at for its
    // end, the deadline and the person's cancel. `most` reads; what was printed before a program ended is read whole.
    static constexpr int kReads = 16;
    static constexpr int kLastReads = 256;
    void read_terminal(int most = kReads) {
        char buf[8192];
        while (master_ >= 0 && most-- > 0) {
            const ssize_t n = ::read(master_, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && errno == EAGAIN) break;
            if (n <= 0) {       // its end: EIO once nothing holds the other side
                close_fd(master_);
                break;
            }
            const std::string_view bytes(buf, static_cast<std::size_t>(n));
            switch (job_.how) {
                case LoginJob::How::Vendor:
                    terminal_.feed(bytes);
                    break;
                case LoginJob::How::ClaudeToken:
                    token_.feed(bytes);
                    if (!url_said_ && url_.feed(bytes)) say_url(url_.take());
                    break;
                case LoginJob::How::ClaudeVerified:
                    if (!paste_.found() && paste_.feed(bytes)) paste_page_ = paste_.take();
                    break;
            }
            wipe(buf, sizeof buf);
        }
        if (job_.how != LoginJob::How::Vendor) return;
        const SecretValue& link = terminal_.link();
        if (job_.provider == "antigravity") {
            if (!link.empty()) say_url(link);
            if (terminal_.asks() && code_sent_ && !asked_again_) {
                // It refused the code: another is a new sign-in (enroll.py run_paste).
                asked_again_ = true;
                log("the vendor asked for a code again");
                stop_vendor();
            } else if (terminal_.asks() && url_said_ && !code_asked_) {
                code_asked_ = true;
                tell(LoginSaid::Kind::CodeWanted);
            }
        } else if (job_.device && !page_said_ && !link.empty() && !terminal_.code().empty()) {
            page_said_ = true;
            std::string page = vendor_device_page(link.bytes(), terminal_.code().bytes());
            tell(LoginSaid::Kind::Page, SecretValue(page));
            wipeBytes(page);
        }
    }

    // The address Claude's program gave its browser's stand-in: the first line of what is there. Always read, so that a
    // second does not lie there and wake the run for ever.
    void read_opened() {
        if (opened_ < 0) return;
        char buf[1024];
        for (int reads = 0; reads < kReads; ++reads) {
            const ssize_t n = ::read(opened_, buf, sizeof buf);
            if (n <= 0) break;
            if (address_.size() + static_cast<std::size_t>(n) > kAddressBytes) wipe_address();     // no address is so long
            address_.append(buf, static_cast<std::size_t>(n));
            wipe(buf, sizeof buf);
        }
        const std::size_t end = address_.rfind('\n');
        if (end == std::string::npos) return;
        const std::string_view line = std::string_view(address_).substr(0, address_.find('\n'));
        SignInTarget target;
        if (!url_said_ && held_.empty() && parseSignInUrl("claude", line, &target)) {
            if (job_.how == LoginJob::How::ClaudeToken) {
                say_url(SecretValue(line));
            } else {
                held_ = SecretValue(line);
                held_until_ = now_ms() + kPastePageHoldMs;
            }
        }
        wipe_address();
    }
    void wipe_address() {
        wipeBytes(address_);
        address_.reserve(kAddressBytes);
    }

    // Claude's address goes out with the page for a browser elsewhere, or alone when that is not printed soon: a window
    // on another machine never sees the one without the other.
    void release() {
        if (job_.how != LoginJob::How::ClaudeVerified) return;
        if (!held_.empty() && (!paste_page_.empty() || now_ms() >= held_until_)) {
            say_url(held_);
            held_.clear();
        }
        if (url_said_ && !page_said_ && !paste_page_.empty()) {
            page_said_ = code_asked_ = true;
            tell(LoginSaid::Kind::Page, paste_page_);
            paste_page_.clear();
        }
    }

    void say_url(const SecretValue& url) {
        if (url_said_ || url.empty()) return;
        url_said_ = true;
        tell(LoginSaid::Kind::Url, url);
    }

    void take(LoginInbox::Item& item) {
        if (stopping_ || pid_ <= 0) return;
        if (item.kind == LoginInbox::Item::Kind::Redirect) {
            if (job_.how != LoginJob::How::Vendor && !code_sent_ && !redirected_) {
                redirected_ = true;
                redirect(item.target, item.value);
            }
            return;
        }
        if (!code_asked_ || code_sent_ || redirected_ || !isSignInCode(item.value)) {
            log("a pasted code, dropped: its sign-in process is not waiting for one");
            return;
        }
        code_sent_ = true;
        terminal_.answered();
        out_.reserve(kSignInCodeBytes + 1);
        out_ = item.value.bytes();
        out_ += '\n';
        if (job_.how != LoginJob::How::Vendor) {
            // Claude sets its terminal as it likes: its echo is off again before the code is there.
            termios t{};
            if (::tcgetattr(master_, &t) == 0) {
                t.c_lflag &= ~static_cast<tcflag_t>(ECHO);
                (void)::tcsetattr(master_, TCSANOW, &t);
            }
        }
        write_code();
        log("the pasted code was handed to its sign-in process");
    }

    void write_code() {
        while (written_ < out_.size() && master_ >= 0) {
            const ssize_t n = ::write(master_, out_.data() + written_, out_.size() - written_);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return;
            written_ += static_cast<std::size_t>(n);
        }
        if (!out_.empty() && (written_ >= out_.size() || master_ < 0)) {
            wipeBytes(out_);
            written_ = 0;
        }
    }

    // A browser's redirect from another machine, replayed once to the program's own listener here: the loopback alone,
    // at the port its address named; localhost on ::1 first, as browsers do. The answer is read and dropped.
    void redirect(const SignInTarget& target, const SecretValue& query) {
        std::string request;
        request.reserve(query.size() + target.path.size() + 256);
        request += "GET " + target.path + "?";
        request += query.bytes();
        request += " HTTP/1.1\r\nHost: " + (target.host.empty() ? std::string("localhost") : target.host) + ":" +
                   std::to_string(target.port) + "\r\nConnection: close\r\n\r\n";
        const std::uint64_t until = now_ms() + kRedirectMs;
        bool sent = false;
        for (const int family : {AF_INET6, AF_INET}) {
            if (sent || (family == AF_INET6 && target.host == "127.0.0.1")) continue;
            int fd = above_two(::socket(family, SOCK_STREAM, 0));
            if (!private_fd(fd, true)) {
                close_fd(fd);
                continue;
            }
            sockaddr_in6 six{};
            six.sin6_family = AF_INET6;
            six.sin6_port = htons(target.port);
            six.sin6_addr = in6addr_loopback;
            sockaddr_in four{};
            four.sin_family = AF_INET;
            four.sin_port = htons(target.port);
            four.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            const int rc = family == AF_INET6 ? ::connect(fd, reinterpret_cast<const sockaddr*>(&six), sizeof six)
                                              : ::connect(fd, reinterpret_cast<const sockaddr*>(&four), sizeof four);
            std::size_t at = 0;
            bool open = rc == 0 || errno == EINPROGRESS;
            while (open && now_ms() < until && !job_.inbox->stopped()) {
                pollfd p[2] = {{fd, static_cast<short>(at < request.size() ? POLLOUT : POLLIN), 0}, {master_, POLLIN, 0}};
                (void)::poll(p, 2, kLookMs);
                if (p[1].revents != 0) read_terminal();     // it may print meanwhile, and must not be held up
                if (p[0].revents == 0) continue;
                if (at < request.size()) {
                    int err = 0;
                    socklen_t size = sizeof err;
                    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &size) != 0 || err != 0) break;
#if defined(MSG_NOSIGNAL)
                    const ssize_t n = ::send(fd, request.data() + at, request.size() - at, MSG_NOSIGNAL);
#else
                    int on = 1;
                    (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
                    const ssize_t n = ::send(fd, request.data() + at, request.size() - at, 0);
#endif
                    if (n < 0 && errno != EAGAIN && errno != EINTR) break;
                    if (n > 0) at += static_cast<std::size_t>(n);
                    sent = sent || n > 0;
                } else {
                    char buf[4096];
                    const ssize_t n = ::read(fd, buf, sizeof buf);
                    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) open = false;
                }
            }
            close_fd(fd);
        }
        wipeBytes(request);
        log(sent ? "the browser's answer was handed to its sign-in process" : "the browser's answer was not replayed");
    }

    // ---- The page.
    bool open_page() {
        listener_ = above_two(::socket(AF_INET, SOCK_STREAM, 0));
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size = sizeof at;
        if (!private_fd(listener_, true) || ::bind(listener_, reinterpret_cast<const sockaddr*>(&at), sizeof at) != 0 ||
            ::listen(listener_, 8) != 0 || ::getsockname(listener_, reinterpret_cast<sockaddr*>(&at), &size) != 0) {
            return false;
        }
        page_.emplace(ntohs(at.sin_port), random_hex(32), random_hex(32), random_hex(16), job_.words,
                      job_.provider == "codex" && !job_.device);
        std::string url = page_->url();
        say_url(SecretValue(url));
        wipeBytes(url);
        return true;
    }

    // Waits up to `most` for anything to do, and answers the browser.
    void serve(std::uint64_t most) {
        std::vector<pollfd> fds;
        for (const int fd : {master_, opened_, job_.inbox->wake_fd()}) {
            if (fd >= 0) fds.push_back({fd, POLLIN, 0});
        }
        if (listener_ >= 0 && connections_.size() < kConnections) fds.push_back({listener_, POLLIN, 0});
        for (const Connection& c : connections_) fds.push_back({c.fd, static_cast<short>(c.out.empty() ? POLLIN : POLLOUT), 0});
        (void)::poll(fds.data(), static_cast<nfds_t>(fds.size()), static_cast<int>(std::min<std::uint64_t>(most, kLookMs)));
        if (listener_ < 0) return;
        while (connections_.size() < kConnections) {
            const int fd = above_two(::accept(listener_, nullptr, nullptr));
            if (fd < 0) break;
            if (!private_fd(fd, true)) {
                ::close(fd);
                continue;
            }
#if defined(SO_NOSIGPIPE)
            int on = 1;
            (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
            connections_.push_back(Connection{fd, {}, {}, 0, now_ms() + kConnectionMs});
        }
        for (Connection& c : connections_) answer(c);
        connections_.erase(std::remove_if(connections_.begin(), connections_.end(), [](const Connection& c) { return c.fd < 0; }),
                           connections_.end());
    }

    // The end of a connection: what it carried, the address and the code among it, goes with it.
    static void drop(Connection& c) {
        close_fd(c.fd);
        wipeBytes(c.in);
        wipeBytes(c.out);
    }

    void answer(Connection& c) {
        char buf[2048];
        while (c.out.empty()) {
            const ssize_t n = ::read(c.fd, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n == 0 || (n < 0 && errno != EAGAIN)) return drop(c);
            if (n < 0) break;
            c.in.append(buf, static_cast<std::size_t>(n));
            LoginPage::Answer a = page_->answer(c.in, LoginPage::Now{phase_, &terminal_.link(), &terminal_.code()});
            if (!a.whole) continue;
            visited_ = visited_ || a.visited;
            told_ = told_ || a.told_the_end;
            c.out.swap(a.bytes);
        }
        while (!c.out.empty()) {
#if defined(MSG_NOSIGNAL)
            const ssize_t n = ::send(c.fd, c.out.data() + c.sent, c.out.size() - c.sent, MSG_NOSIGNAL);
#else
            const ssize_t n = ::send(c.fd, c.out.data() + c.sent, c.out.size() - c.sent, 0);
#endif
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && errno == EAGAIN) break;
            if (n <= 0) return drop(c);
            c.sent += static_cast<std::size_t>(n);
            if (c.sent == c.out.size()) {
                (void)::shutdown(c.fd, SHUT_WR);
                return drop(c);
            }
        }
        if (now_ms() >= c.until) drop(c);
    }

    LoginEnd finish_page(LoginEnd end) {
        if (listener_ < 0) return end;
        phase_ = end.kind == LoginEnd::Kind::SignedIn          ? LoginPage::Phase::SignedIn
                 : job_.provider == "codex" && refused_device_ ? LoginPage::Phase::Refused
                                                               : LoginPage::Phase::Failed;
        for (const std::uint64_t until = now_ms() + kPageLingerMs;
             visited_ && !told_ && now_ms() < until && !job_.inbox->stopped();) {
            serve(until - now_ms());
        }
        return end;
    }

    // ---- How it ended.
    LoginEnd vendor_end() {
        if (asked_again_) return exited(login_status::kAskedAgain);
        if (stopping_) return ended("it was ended");
        const int failed = terminal_.failed_status(exit_);
        refused_device_ = job_.provider == "codex" && failed == login_status::kAskedAgain;
        // Muse's program may end badly after a good login: Muse itself is asked (enroll.py Login.poll).
        if (refused_device_ || (exit_ != 0 && job_.provider != "muse")) return exited(failed);
        phase_ = LoginPage::Phase::Saving;
        const int status = with_retries([this] {
            const int out = home_->commit();
            // Antigravity's own file may land a moment after its program ended.
            return out == login_status::kNotKept && job_.provider == "antigravity" && !home_->journalled() ? LoginHome::kAgain
                                                                                                          : out;
        });
        if (status == login_status::kOk) return LoginEnd{LoginEnd::Kind::SignedIn, {}, {}, {}};
        if (!home_->trouble().empty()) log(home_->trouble());
        return exited(status == LoginHome::kAgain ? login_status::kNotKept : status == login_status::kFailed ? failed : status);
    }

    LoginEnd claude_end() {
        if (job_.how == LoginJob::How::ClaudeToken) {
            // The last login it printed, one printed as it was being ended too: the person did sign in.
            if (token_.finish() && (exit_ == 0 || stopping_)) return LoginEnd{LoginEnd::Kind::Token, token_.take(), {}, {}};
            if (token_.passedOver() != 0) {
                log("a login-shaped run of " + std::to_string(token_.passedOver()) + " bytes was passed over (a login is " +
                    std::to_string(kSubscriptionTokenBytes) + ")");
            }
            return stopping_ ? ended("it was ended") : exited(exit_);
        }
        if (stopping_) return ended("it was ended");
        if (exit_ != 0) return exited(exit_);
        std::string said;
        Talk status(job_, stage_, kStatusMs);
        const bool asked = status.started();
        const std::optional<int> code = asked ? status.all(said) : std::nullopt;
        const std::string email = code && *code == 0 ? claude_status_email(said) : std::string();
        wipeBytes(said);
        if (email.empty()) {
            log(!asked ? "Claude was not asked who signed in"
                : !code           ? "Claude did not answer who signed in in time"
                                  : "Claude did not say who signed in: it exited " + std::to_string(*code));
            return exited(login_status::kNotPersonal);
        }
        LoginEnd end = exited(login_status::kNotPersonal);
        const int fd = ::open((stage_ + "/.claude/.credentials.json").c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        struct stat st{};
        if (fd >= 0 && ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == ::geteuid() && st.st_nlink == 1 &&
            (st.st_mode & 077) == 0 && st.st_size > 0 && st.st_size <= 65536) {
            std::string raw(static_cast<std::size_t>(st.st_size), '\0');
            const std::uint64_t at = day_ms();
            if (::read(fd, raw.data(), raw.size()) == static_cast<ssize_t>(raw.size())) {
                if (const auto grant = claude_grant(raw, at)) {
                    end = LoginEnd{LoginEnd::Kind::ClaudeLogin, claude_login_record(email, grant->grant, at), email, {}};
                }
            }
            wipeBytes(raw);
        }
        if (fd >= 0) ::close(fd);
        if (end.kind == LoginEnd::Kind::Ended) log("Claude left no whole login");
        return end;
    }

    const LoginJob& job_;
    std::unique_ptr<LoginHome> home_;
    std::string stage_;
    VendorTerminal terminal_;
    TokenScanner token_;
    UrlScanner url_{"claude"};
    UrlScanner paste_{"claude", claudePastePage};
    SecretValue paste_page_;
    SecretValue held_;
    static constexpr std::size_t kAddressBytes = 2 * kSignInUrlBytes;
    std::string address_;
    std::uint64_t held_until_ = 0;
    int master_ = -1;
    int slave_ = -1;
    int opened_ = -1;
    pid_t pid_ = -1;
    int exit_ = -1;
    std::uint64_t kill_at_ = 0;
    std::string out_;               // what of the code is still to write
    std::size_t written_ = 0;
    bool started_ = false;
    bool stopping_ = false;
    bool gone_ = false;
    bool url_said_ = false;
    bool page_said_ = false;
    bool code_asked_ = false;
    bool code_sent_ = false;
    bool asked_again_ = false;
    bool redirected_ = false;
    bool refused_device_ = false;
    int listener_ = -1;
    std::optional<LoginPage> page_;
    std::vector<Connection> connections_;
    LoginPage::Phase phase_ = LoginPage::Phase::Pending;
    bool visited_ = false;
    bool told_ = false;
};

}  // namespace

LoginInbox::LoginInbox() {
    if (pipe_pair(wake_, true) && private_fd(wake_[1], true)) return;
    close_fd(wake_[0]);     // no descriptor left: what is put here is seen at the run's next look instead
    close_fd(wake_[1]);
}

LoginInbox::~LoginInbox() {
    close_fd(wake_[0]);
    close_fd(wake_[1]);
}

void LoginInbox::put(Item item) {
    {
        const std::lock_guard<std::mutex> lock(mu_);
        items_.push_back(std::move(item));
    }
    if (wake_[1] >= 0) (void)!::write(wake_[1], "x", 1);
}

void LoginInbox::code(SecretValue code) { put(Item{Item::Kind::Code, std::move(code), {}}); }

void LoginInbox::redirect(SignInTarget target, SecretValue query) {
    put(Item{Item::Kind::Redirect, std::move(query), std::move(target)});
}

void LoginInbox::stop() {
    {
        const std::lock_guard<std::mutex> lock(mu_);
        stopped_ = true;
    }
    if (wake_[1] >= 0) (void)!::write(wake_[1], "x", 1);
}

bool LoginInbox::stopped() const {
    const std::lock_guard<std::mutex> lock(mu_);
    return stopped_;
}

std::deque<LoginInbox::Item> LoginInbox::take() {
    char buf[64];
    while (wake_[0] >= 0 && ::read(wake_[0], buf, sizeof buf) > 0) {
    }
    std::deque<Item> out;
    const std::lock_guard<std::mutex> lock(mu_);
    out.swap(items_);
    return out;
}

LoginCommand::~LoginCommand() {
    for (int& fd : keep) close_fd(fd);
}

LoginEnd run_login(const LoginJob& job) {
    if (!job.inbox || !job.command) return LoginEnd{LoginEnd::Kind::Ended, {}, {}, "nothing starts a sign-in here"};
    // A program that ends before it has read a line is an error of the write, never the server's end.
    static std::once_flag pipes;
    std::call_once(pipes, [] {
        struct sigaction now{};
        if (::sigaction(SIGPIPE, nullptr, &now) == 0 && now.sa_handler == SIG_DFL) (void)::signal(SIGPIPE, SIG_IGN);
    });
    Run run(job);
    return run.go();
}

std::string login_directory(const std::string& home) { return LoginHome::beside(home); }

bool login_pending(const std::string& home) {
    struct stat st{};
    return ::lstat((LoginHome::beside(home) + "/record").c_str(), &st) == 0;
}

void sweep_login(const std::string& home, const std::string& provider, const std::string& account) {
    std::string why;
    LoginHome::Env env;
    env.account = account;
    env.now_ms = day_ms;
    if (const auto held = LoginHome::open(home, provider, std::move(env), &why)) (void)held->settle();
}

}  // namespace nexus::app::signin
