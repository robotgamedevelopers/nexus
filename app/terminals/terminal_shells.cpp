#include "terminal_shells.h"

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
    std::uint64_t history_first = 0;
    std::vector<std::pair<std::uint64_t, LineRef>> kept;    // each kept line's revision and painted text
    HistoryRef history;             // `kept` as last given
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

// Brings `kept`, the lines numbered from `first`, up to what `screen` keeps now; true when anything changed. Lines leave
// at either end (the oldest past the most, the newest when a taller screen takes them back) and come at the last.
bool follow_history(const TerminalScreen& screen, std::uint64_t& first,
                    std::vector<std::pair<std::uint64_t, LineRef>>& kept) {
    const auto now = screen.history();
    bool changed = false;
    if (now.first != first) {
        const std::uint64_t gone = now.first > first ? now.first - first : kept.size();
        kept.erase(kept.begin(), kept.begin() + static_cast<std::ptrdiff_t>(std::min<std::uint64_t>(gone, kept.size())));
        first = now.first;
        changed = true;
    }
    while (!kept.empty() && (kept.size() > now.count || kept.back().first != screen.history_revision(
                                                            static_cast<std::uint32_t>(kept.size() - 1)))) {
        kept.pop_back();
        changed = true;
    }
    while (kept.size() < now.count) {
        const auto at = static_cast<std::uint32_t>(kept.size());
        const std::uint64_t revision = screen.history_revision(at);
        kept.emplace_back(revision, std::make_shared<const std::string>(screen.history_row(at)));
        changed = true;
    }
    return changed;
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
    for (const auto& [id, t] : running_) {
        if (t->output_ended && t->process) return 50;
    }
    return closing_.empty() ? -1 : 50;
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
        }
        if (exited) {
            t.process.reset();
            end(t, ended_code(status.signaled, status.code));
        }
    }
    const auto now = Clock::now();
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
    if (t.shown && t.shown_revision == revision && t.shown->modes == modes && t.shown->ended == t.ended &&
        t.shown->columns == t.columns && t.shown->rows == t.rows) {
        return t.shown;
    }
    auto v = std::make_shared<TerminalView>();
    v->id = t.id;
    v->opener = t.opener;
    v->modes = modes;
    v->ended = t.ended;
    v->columns = t.columns;
    v->rows = t.rows;
    if (t.screen) {
        v->title = t.screen->title();
        const auto cursor = t.screen->cursor();
        v->cursor_column = cursor.column;
        v->cursor_row = cursor.row;
        v->cursor_hidden = !cursor.visible;
        v->alternate = t.screen->alternate();
        if (follow_history(*t.screen, t.history_first, t.kept) || !t.history) {
            auto lines = std::make_shared<std::vector<LineRef>>();
            lines->reserve(t.kept.size());
            for (const auto& [rev, line] : t.kept) lines->push_back(line);
            t.history = std::move(lines);
        }
        v->history_first = t.history_first;
        v->history = t.history;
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
    for (auto& e : ended_) out.ended.push_back(std::move(e));
    ended_.clear();
}

}  // namespace nexus::app::terminals
