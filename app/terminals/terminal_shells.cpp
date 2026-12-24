#include "terminal_shells.h"

#include "foreground.h"

#include <pwd.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace nexus::app::terminals {

namespace platform = core::platform;

struct TerminalShells::Running {
    TerminalId id = 0;
    std::string opener;
    platform::Handle controller;
    std::unique_ptr<platform::Process> process;     // null: never started, or handed to Closing
    std::unique_ptr<TerminalScreen> screen;         // null: this server has none, and `ended` says so
    TerminalModes modes;
    InputBytes pending;             // input the pseudoterminal has not taken yet, in order
    std::size_t taken = 0;          // of `pending`, from its start: what it took, wiped
    std::size_t answers = 0;        // bytes of the emulator's put in `pending` since it was last empty
    std::size_t waiting() const { return pending.size() - taken; }
    std::string ended;
    bool output_ended = false;
    std::vector<std::pair<std::uint64_t, LineRef>> lines;   // each row's revision and painted text
    KeptLines history;
    std::string title;              // the program's, at the last look
    int foreground = -1;            // the foreground process group at the last look
    bool looked = false;
    std::string remote;             // where that group's ssh goes; empty when it is not ssh
    TabLabel label;
    std::string directory;          // where the foreground worked at the last look
    std::uint32_t columns = 0, rows = 0;
    TerminalRef shown;              // the view last given, while nothing it shows changed
    std::uint64_t shown_revision = 0;

    ~Running() { wipe(pending); }
};

namespace {

using Clock = std::chrono::steady_clock;

bool is_directory(const std::string& path) {
    struct stat st{};
    return !path.empty() && ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// Only while the process is ours to signal: after it is reaped its number may be another's.
void signal_group(const platform::Process& p, int sig) {
    if (!p.running()) return;
    const auto pid = static_cast<pid_t>(p.pid());
    (void)::kill(-pid, sig);
    (void)::kill(pid, sig);
}

// Whether the process is gone, reaping it if it just ended.
bool gone(platform::Process& p, platform::ExitStatus& status) {
    if (!p.running()) return true;
    bool ended = false;
    return !p.poll(ended, status).ok() || ended;
}

double seconds() { return std::chrono::duration<double>(Clock::now().time_since_epoch()).count(); }

const std::string& host_name() {
    static const std::string name = [] {
        char given[256] = {};
        return ::gethostname(given, sizeof given - 1) == 0 ? std::string(given) : std::string();
    }();
    return name;
}

// A directory a shell can start in.
bool can_enter(const std::string& path) { return is_directory(path) && ::access(path.c_str(), X_OK) == 0; }

bool starts_with(const std::string& s, std::string_view prefix) { return s.compare(0, prefix.size(), prefix) == 0; }

}  // namespace

ShellLaunch login_shell(const std::vector<std::string>& environment) {
    ShellLaunch out;
    std::string shell;
    for (const std::string& var : environment) {
        if (starts_with(var, "NEXUS_") || starts_with(var, "TERM=") || starts_with(var, "COLORTERM=")) continue;
        if (starts_with(var, "SHELL=")) shell = var.substr(6);
        if (starts_with(var, "HOME=")) out.home = var.substr(5);
        out.environment.push_back(var);
    }
    // The re-entrant form: the engine's loop asks the password database too, on its own thread.
    passwd entry{};
    passwd* pw = nullptr;
    std::vector<char> names(16384);
    if (::getpwuid_r(::getuid(), &entry, names.data(), names.size(), &pw) != 0) pw = nullptr;
    if ((shell.empty() || shell[0] != '/') && pw != nullptr && pw->pw_shell != nullptr) shell = pw->pw_shell;
    if (shell.empty() || shell[0] != '/') shell = "/bin/sh";
    if (out.home.empty() && pw != nullptr && pw->pw_dir != nullptr) {
        out.home = pw->pw_dir;
        out.environment.push_back("HOME=" + out.home);
    }
    out.environment.push_back("TERM=xterm-256color");
    out.environment.push_back("COLORTERM=truecolor");
    out.program = shell;
    out.arguments = {"-l"};
    return out;
}

TerminalShells::TerminalShells(ShellLaunch launch, ScreenFactory screens)
    : launch_(std::move(launch)), screens_(std::move(screens)) {}

TerminalShells::~TerminalShells() {
    for (auto& [id, t] : running_) hang_up(*t);
    running_.clear();   // closes every pseudoterminal: a shell still reading it gets its hang-up
    const auto until = Clock::now() + std::chrono::milliseconds(200);
    platform::ExitStatus status;
    for (;;) {
        bool all = true;
        for (Closing& c : closing_) all = gone(*c.process, status) && all;
        if (all || Clock::now() >= until) break;
        ::usleep(10 * 1000);
    }
    for (Closing& c : closing_) {
        if (gone(*c.process, status)) continue;
        signal_group(*c.process, SIGKILL);
        c.process->abandon_unreaped();
    }
}

void TerminalShells::apply(TerminalEffect e) {
    const auto it = running_.find(e.id);
    switch (e.kind) {
        case TerminalEffect::Kind::None:
            return;
        case TerminalEffect::Kind::Spawn:
            spawn(e);
            return;
        case TerminalEffect::Kind::Write:
            if (it != running_.end() && it->second->process) {
                Running& t = *it->second;
                if (t.waiting() + e.input.size() > kPendingLimit) {
                    std::fprintf(stderr, "nexus engine: terminal %llu's shell is not reading its input; %zu bytes were "
                                 "not sent\n", static_cast<unsigned long long>(e.id), e.input.size());
                } else {
                    t.pending.insert(t.pending.end(), e.input.begin(), e.input.end());
                    flush(t);
                }
            }
            wipe(e.input);
            return;
        case TerminalEffect::Kind::Resize:
            if (it != running_.end()) {
                Running& t = *it->second;
                t.columns = e.columns;
                t.rows = e.rows;
                if (t.screen) t.screen->resize(e.columns, e.rows);
                if (t.process) {
                    (void)platform::resize_terminal(t.controller, static_cast<std::uint16_t>(e.columns),
                                                    static_cast<std::uint16_t>(e.rows));
                }
                changed_ = true;
            }
            return;
        case TerminalEffect::Kind::Close:
            if (it != running_.end()) {
                hang_up(*it->second);
                running_.erase(it);
                changed_ = true;
            }
            return;
    }
}

void TerminalShells::spawn(const TerminalEffect& e) {
    auto owned = std::make_unique<Running>();
    Running& t = *owned;
    t.id = e.id;
    t.opener = e.opener;
    t.columns = e.columns;
    t.rows = e.rows;
    running_[e.id] = std::move(owned);
    changed_ = true;

    std::string why = "no-emulator";
    if (screens_) t.screen = screens_(e.columns, e.rows, why);
    if (!t.screen) {
        end(t, "failed " + why);
        return;
    }
    platform::Handle terminal;
    if (const auto s = platform::open_terminal(t.controller, terminal, static_cast<std::uint16_t>(e.columns),
                                               static_cast<std::uint16_t>(e.rows)); !s.ok()) {
        end(t, "failed " + s.what);
        return;
    }
    platform::SpawnOptions o;
    o.argv.push_back(launch_.program);
    o.argv.insert(o.argv.end(), launch_.arguments.begin(), launch_.arguments.end());
    o.inherit_environment = false;
    o.environment = launch_.environment;
    o.directory = can_enter(e.directory) ? e.directory : can_enter(launch_.home) ? launch_.home : "/";
    o.handles = {{0, terminal.get()}, {1, terminal.get()}, {2, terminal.get()}};
    o.terminal = true;
    o.defer_reap = true;    // so that the end of the server never waits for it
    auto process = std::make_unique<platform::Process>();
    if (const auto s = platform::Process::spawn(o, *process); !s.ok()) {
        t.controller.reset();
        end(t, "failed " + s.what);
        return;
    }
    t.process = std::move(process);
    t.directory = o.directory;
}

void TerminalShells::flush(Running& t) {
    while (t.waiting() != 0 && t.controller.valid()) {
        std::uint8_t* at = t.pending.data() + t.taken;
        const ssize_t n = ::write(static_cast<int>(t.controller.get()), at, t.waiting());
        if (n > 0) {
            // The bytes the shell took leave memory: they are overwritten, not just dropped.
            std::memset(at, 0, static_cast<std::size_t>(n));
            t.taken += static_cast<std::size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            break;      // EAGAIN: the rest waits for POLLOUT; an error: the read sees the end
        }
    }
    if (t.taken == t.pending.size()) {
        t.pending.clear();
        t.taken = t.answers = 0;
    } else if (t.taken > kPendingLimit) {
        t.pending.erase(t.pending.begin(), t.pending.begin() + static_cast<std::ptrdiff_t>(t.taken));
        t.taken = 0;
    }
}

void TerminalShells::end(Running& t, std::string how) {
    t.ended = how;
    wipe(t.pending);
    t.taken = 0;
    ended_.emplace_back(t.id, std::move(how));
    changed_ = true;
}

void TerminalShells::hang_up(Running& t) {
    if (!t.process) return;
    signal_group(*t.process, SIGHUP);
    closing_.push_back(Closing{std::move(t.process), Clock::now(), false, false});
}

void TerminalShells::fds(std::vector<pollfd>& out) const {
    for (const auto& [id, t] : running_) {
        if (t->controller.valid() && !t->output_ended) {
            out.push_back(pollfd{static_cast<int>(t->controller.get()),
                                 static_cast<short>(POLLIN | (t->waiting() == 0 ? 0 : POLLOUT)), 0});
        }
    }
}

int TerminalShells::wait_ms() const {
    bool running = false;
    for (const auto& [id, t] : running_) {
        if (t->output_ended && t->process) return 50;
        running = running || t->process;
    }
    if (!closing_.empty()) return 50;
    if (!running) return -1;
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(watch_at_ - Clock::now()).count();
    return static_cast<int>(std::clamp<std::int64_t>(left, 0, kWatchEvery.count()));
}

// The title the program set, else the shell's name (v1: pr/terminal.h prTerminalTitle).
std::string TerminalShells::own_title(const Running& t) const {
    std::string title = t.screen->title();
    return title.empty() ? launch_.program.substr(launch_.program.rfind('/') + 1) : title;
}

// Reads what runs in the terminal's foreground, for its title.
void TerminalShells::watch(Running& t) {
    const int shell = static_cast<int>(t.process->pid());
    const int group = foreground_group(shell);
    if (!t.looked || foreground_unsettled(t.foreground, group, shell, t.remote)) {
        t.remote = remote_label(ssh_destination(arguments_of(group, "ssh")), launch_.machines);
    }
    t.looked = true;
    t.foreground = group;
    t.title = own_title(t);
    t.label.observe(t.remote, t.title, seconds());
    // Its own word for it, else the process's (v1: prTerminalWorkingDirectory); the last known where neither says.
    std::string directory = path_of_url(t.screen->directory_url(), host_name());
    if (directory.empty()) directory = directory_of(group);
    if (directory.empty()) directory = directory_of(shell);
    if (!directory.empty()) t.directory = std::move(directory);
    if (t.shown && (t.shown->title != t.label.label(t.title) || t.shown->directory != t.directory)) changed_ = true;
}

bool TerminalShells::serve() {
    for (auto& [id, owned] : running_) {
        Running& t = *owned;
        // Reaped before the read, so that every byte the shell wrote before it ended is on the screen its end is told
        // with.
        platform::ExitStatus status;
        const bool exited = t.process && gone(*t.process, status);
        if (t.controller.valid() && !t.output_ended) {
            flush(t);
            char buffer[16384];
            std::size_t taken = 0;
            // A shell that ended has all it wrote read now: nothing reads it later.
            while (exited || taken < kReadBudget) {
                const ssize_t n = ::read(static_cast<int>(t.controller.get()), buffer, sizeof buffer);
                if (n > 0) {
                    taken += static_cast<std::size_t>(n);
                    t.screen->write(buffer, static_cast<std::size_t>(n));
                    t.modes.feed(std::string_view(buffer, static_cast<std::size_t>(n)));
                    changed_ = true;
                    // A program the shell left behind may write for ever: past what a pseudoterminal holds, it is not
                    // the shell's last output.
                    if (exited && taken >= 4 * kReadBudget) break;
                } else if (n < 0 && errno == EINTR) {
                    continue;
                } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    break;
                } else {
                    t.output_ended = true;   // 0, or EIO once every descriptor of the terminal is closed (Linux)
                    break;
                }
            }
            std::memset(buffer, 0, sizeof buffer);
            // The emulator's answers to the program go back to it, unless it asks without reading them.
            answer_.clear();
            t.screen->take_answer(answer_);
            if (t.answers + answer_.size() <= kAnswerLimit) {
                t.answers += answer_.size();
                t.pending.insert(t.pending.end(), answer_.begin(), answer_.end());
            }
            flush(t);
            if (t.process && !exited && own_title(t) != t.title) watch(t);      // whose title it is, told as it comes
        }
        if (exited) {
            if (t.screen) {
                // Its foreground went with it: an ssh's name is not left on it (v1: a shell that is gone has no group).
                t.remote.clear();
                t.title = own_title(t);
                t.label.observe({}, t.title, seconds());
            }
            t.process.reset();
            end(t, ended_code(status.signaled, status.code));
        }
    }
    const auto now = Clock::now();
    if (now >= watch_at_) {
        for (auto& [id, t] : running_) {
            if (t->process && t->screen) watch(*t);
        }
        watch_at_ = now + kWatchEvery;
    }
    for (auto it = closing_.begin(); it != closing_.end();) {
        platform::ExitStatus status;
        if (gone(*it->process, status)) {
            it = closing_.erase(it);
            continue;
        }
        const auto elapsed = now - it->closed_at;
        if (!it->termed && elapsed >= std::chrono::seconds(1)) {
            signal_group(*it->process, SIGTERM);
            it->termed = true;
        }
        if (!it->killed && elapsed >= std::chrono::seconds(2)) {
            signal_group(*it->process, SIGKILL);
            it->killed = true;
        }
        ++it;
    }
    return changed_;
}

TerminalRef TerminalShells::view(Running& t) {
    const std::string modes = t.modes.text();
    const std::uint64_t revision = t.screen ? t.screen->revision() : 0;
    const std::string title = t.screen ? t.label.label(own_title(t)) : std::string();
    if (t.shown && t.shown_revision == revision && t.shown->title == title &&
        t.shown->directory == t.directory &&
        t.shown->modes == modes && t.shown->ended == t.ended &&
        t.shown->columns == t.columns && t.shown->rows == t.rows) {
        return t.shown;
    }
    auto v = std::make_shared<TerminalView>();
    v->id = t.id;
    v->opener = t.opener;
    v->title = title;
    v->directory = t.directory;
    v->modes = modes;
    v->ended = t.ended;
    v->columns = t.columns;
    v->rows = t.rows;
    if (t.screen) {
        const auto cursor = t.screen->cursor();
        v->cursor_column = cursor.column;
        v->cursor_row = cursor.row;
        v->cursor_hidden = !cursor.visible;
        v->alternate = t.screen->alternate();
        t.history.follow(*t.screen);
        v->history_first = t.history.first();
        v->history = t.history.lines();
        t.lines.resize(t.rows);
        for (std::uint32_t r = 0; r < t.rows; ++r) {
            auto& [held, line] = t.lines[r];
            const std::uint64_t rev = t.screen->row_revision(r);
            if (!line || held != rev) {
                line = std::make_shared<const std::string>(t.screen->row(r));
                held = rev;
            }
        }
    } else {
        t.lines.assign(t.rows, {0, std::make_shared<const std::string>()});    // no emulator: an empty screen
    }
    v->lines.reserve(t.rows);
    for (const auto& [rev, line] : t.lines) v->lines.push_back(line);
    t.shown = v;
    t.shown_revision = revision;
    return v;
}

void TerminalShells::report(TerminalReport& out) {
    changed_ = false;
    out.views.clear();
    for (auto& [id, t] : running_) out.views.push_back(view(*t));
    take_ended(out.ended);
}

void TerminalShells::take_ended(std::vector<std::pair<TerminalId, std::string>>& out) {
    for (auto& e : ended_) out.push_back(std::move(e));
    ended_.clear();
}

}  // namespace nexus::app::terminals
