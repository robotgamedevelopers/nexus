// nexus core: the daemon, `core run`. See daemon.h.
#include "supervisor/daemon.h"

#include <utility>
#include <vector>

namespace nexus::core::supervisor {

namespace {

// A shell that ends is started again at most this often while rescue shows.
constexpr std::int64_t kShellRestartMs = 1000;

void feed_text(rescue::DisplayRuntime& runtime, const std::string& text) {
    runtime.feed_pty(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
}

}  // namespace

ShellTerminal::ShellTerminal(std::string root, std::string core_id)
    : root_(std::move(root)), core_id_(std::move(core_id)) {}

Status ShellTerminal::start(std::uint16_t cols, std::uint16_t rows) {
    platform::Handle controller, terminal;
    if (Status s = platform::open_terminal(controller, terminal, cols, rows); !s.ok()) {
        return s;
    }
    std::string shell;
    if (!platform::environment_value("SHELL", shell) || shell.empty() || shell[0] != '/') {
        shell = "/bin/sh";
    }
    std::string path;
    (void)platform::environment_value("PATH", path);
    if (!core_id_.empty()) {
        path = root_ + "/cores/" + core_id_ + (path.empty() ? "" : ":" + path);
    }
    platform::SpawnOptions sp{};
    sp.argv = {shell, "-i"};
    sp.inherit_environment = false;
    for (const std::string& entry : platform::environment_entries()) {
        const std::string name = entry.substr(0, entry.find('='));
        if (name != "TERM" && name != "PATH" && name != "NEXUS_CORE_ROOT") {
            sp.environment.push_back(entry);
        }
    }
    sp.environment.push_back("TERM=xterm");
    sp.environment.push_back("PATH=" + path);
    sp.environment.push_back("NEXUS_CORE_ROOT=" + root_);
    sp.directory = root_;
    sp.handles = {{0, terminal.get()}, {1, terminal.get()}, {2, terminal.get()}};
    sp.terminal = true;
    if (Status s = platform::Process::spawn(sp, shell_); !s.ok()) {
        return s;
    }
    controller_ = std::move(controller);
    return Status{};
}

bool ShellTerminal::running() {
    if (!shell_.running()) {
        return false;
    }
    bool ended = false;
    platform::ExitStatus status{};
    if (!shell_.poll(ended, status).ok() || ended) {
        controller_.reset();
        return false;
    }
    return true;
}

void ShellTerminal::read(std::vector<std::uint8_t>& out) {
    std::uint8_t buf[4096];
    for (int i = 0; i < 16 && controller_.valid(); ++i) {
        std::size_t got = 0;
        if (!platform::read_terminal(controller_, buf, sizeof buf, got).ok() || got == 0) {
            return;
        }
        out.insert(out.end(), buf, buf + got);
    }
}

Status ShellTerminal::write(const std::vector<std::uint8_t>& bytes) {
    return platform::write_all(controller_, bytes.data(), bytes.size());
}

Daemon::Daemon(DaemonOptions options, Supervisor& supervisor, AppPeer& peer, rescue::DisplayRuntime& runtime,
               boot::Clock& clock, std::FILE* log, DaemonObserver* observer, RescueTerminal* terminal)
    : options_(std::move(options)),
      supervisor_(supervisor),
      peer_(peer),
      runtime_(runtime),
      clock_(clock),
      log_(log),
      observer_(observer),
      terminal_(terminal) {}

void Daemon::note(const char* where, const platform::Status& status) {
    if (status.ok()) {
        return;
    }
    // The same fault frame after frame is written once.
    const std::string line = std::string(where) + ": " + status.what;
    if (line == last_note_) {
        return;
    }
    last_note_ = line;
    if (log_ != nullptr) {
        std::fprintf(log_, "nexus core run: %s\n", line.c_str());
        std::fflush(log_);
    }
}

void Daemon::start() {
    started_ms_ = clock_.now_ms();
    note("start", supervisor_.start());
    if (observer_ != nullptr) {
        observer_->on_daemon("start");
    }
}

void Daemon::step() {
    interface::FrameTick tick{};
    note("frame", runtime_.step_frame(supervisor_, tick));
    std::vector<std::uint8_t> typed;
    for (int i = 0; i < options_.max_inputs_per_frame; ++i) {
        bool had = false;
        interface::Message message{};
        window::OwnerId target = 0;
        std::vector<std::uint8_t> pty;
        const platform::Status routed = runtime_.route_next_input(had, message, target, pty);
        note("input", routed);
        if (!routed.ok() || !had) {
            break;
        }
        if (target != window::kRescueOwner && target != 0) {
            peer_.send_input(target, message);
        }
        typed.insert(typed.end(), pty.begin(), pty.end());
    }
    const std::int64_t now = clock_.now_ms();
    tend_terminal(typed, now);
    if (!marked_ && now >= started_ms_ && now - started_ms_ >= options_.mark_after_ms) {
        mark_good();
    }
}

void Daemon::tend_terminal(const std::vector<std::uint8_t>& typed, std::int64_t now) {
    if (terminal_ == nullptr) {
        return;
    }
    bool running = terminal_->running();
    if (terminal_was_running_ && !running) {
        terminal_was_running_ = false;
        feed_text(runtime_, "\r\n[the shell ended]\r\n");
        if (observer_ != nullptr) {
            observer_->on_daemon("shell_end");
        }
    }
    const bool due = terminal_started_ms_ == 0 || now - terminal_started_ms_ >= kShellRestartMs;
    if (!running && runtime_.rescue().active() && due && !terminal_refused_) {
        terminal_started_ms_ = now;
        const rescue::Grid& grid = runtime_.rescue().grid();
        const platform::Status s = terminal_->start(grid.cols(), grid.rows());
        if (s.ok()) {
            running = true;
            terminal_was_running_ = true;
            if (observer_ != nullptr) {
                observer_->on_daemon("shell");
            }
        } else {
            note("shell", s);
            feed_text(runtime_, "[no shell: " + s.what + "; core's verbs run over ssh]\r\n");
            terminal_refused_ = s.code == platform::Code::os || s.code == platform::Code::invalid;
        }
    }
    terminal_was_running_ = running;
    if (!running) {
        return;
    }
    if (!typed.empty()) {
        note("shell input", terminal_->write(typed));
    }
    std::vector<std::uint8_t> out;
    terminal_->read(out);
    if (!out.empty()) {
        runtime_.feed_pty(out.data(), out.size());
    }
}

void Daemon::mark_good() {
    const std::string dir = options_.root + "/cores/" + options_.core_id;
    if (!options_.core_id.empty() && platform::directory_exists(dir)) {
        const platform::Status s = boot::mark_good(options_.root, options_.core_id);
        if (s.code == platform::Code::busy) {
            return;  // the launcher holds the judge's lock for a moment: the next frame marks
        }
        note("good mark", s);
    }
    marked_ = true;
    if (observer_ != nullptr) {
        observer_->on_daemon("mark");
    }
}

}  // namespace nexus::core::supervisor
