// nexus core: the daemon, `core run`. See daemon.h.
#include "supervisor/daemon.h"
#include <chrono>
#include <thread>

#include <utility>
#include <vector>

namespace nexus::core::supervisor {

namespace {

// A shell that ends is started again at most this often while rescue shows.
constexpr std::int64_t kShellRestartMs = 1000;

// How long a control client has to send its request line, and the most clients answered in one frame.
constexpr int kRequestMs = 200;
constexpr int kRequestsPerFrame = 4;

void feed_text(rescue::DisplayRuntime& runtime, const std::string& text) {
    runtime.feed_pty(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
}

const char* phase_word(Phase p) {
    switch (p) {
        case Phase::stopped:
            return "stopped";
        case Phase::running:
            return "running";
        case Phase::checking:
            return "checking";
        case Phase::ready_to_switch:
            return "ready_to_switch";
        case Phase::probation:
            return "probation";
        case Phase::rollback_pending:
            return "rollback_pending";
        case Phase::restarting_last_good:
            return "restarting";
        case Phase::rescue:
            return "rescue";
    }
    return "stopped";
}

std::string answer(const platform::Status& s, const std::string& ok_text) {
    return s.ok() ? "ok " + ok_text : "error " + s.what;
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
    live_ = LiveSwap{};
    started_ms_ = clock_.now_ms();
    note("start", supervisor_.start());
    std::string queued;
    if (platform::read_file(options_.root + "/swap.next", 256, queued).ok()) {
        queued_swap_ = queued.substr(0, queued.find('\n'));
        note("queued swap", platform::remove_file(options_.root + "/swap.next"));
    }
    if (observer_ != nullptr) {
        observer_->on_daemon("start");
    }
}

void Daemon::step() {
    interface::FrameTick tick{};
    note("frame", runtime_.step_frame(supervisor_, tick));
    live_.observe(supervisor_);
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
    take_queued_swap();
    if (!marked_ && now >= started_ms_ && now - started_ms_ >= options_.mark_after_ms && now >= mark_retry_ms_) {
        mark_good(now);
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

void Daemon::take_queued_swap() {
    const Phase phase = supervisor_.snapshot().phase;
    if (queued_swap_.empty() || (phase != Phase::running && phase != Phase::rescue)) {
        return;
    }
    const std::string id = std::move(queued_swap_);
    queued_swap_.clear();
    note("queued swap", live_.begin(supervisor_, id));
}

std::string Daemon::control(const std::string& request) {
    std::vector<std::string> words;
    for (std::size_t at = 0; at < request.size();) {
        const std::size_t end = request.find(' ', at);
        const std::string word = request.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (!word.empty()) {
            words.push_back(word);
        }
        at = end == std::string::npos ? request.size() : end + 1;
    }
    const std::string verb = words.empty() ? "" : words[0];
    const std::string arg = words.size() > 1 ? words[1] : "";
    const StatusSnapshot snap = supervisor_.snapshot();
    if (verb == "status" && words.size() == 1) {
        return std::string("ok phase=") + phase_word(snap.phase) + " last_good=" + (snap.last_good.empty() ? "(none)" : snap.last_good) +
               " candidate=" + (snap.candidate.empty() ? "(none)" : snap.candidate) +
               " shun_count=" + std::to_string(snap.shun_count);
    }
    if (verb == "swap" && words.size() == 2) {
        return answer(live_.begin(supervisor_, arg), "swapping to " + arg + ": its check, then probation");
    }
    if (verb == "rollback" && words.size() <= 2) {
        if (live_.in_progress() && (arg.empty() || arg == snap.last_good)) {
            const std::string lkg = live_.last_known_good();
            return answer(live_.abort(supervisor_),
                          "rolling back to last-known-good " + (lkg.empty() ? std::string("(none)") : lkg));
        }
        const Status s = supervisor_.rollback_to(arg);
        return answer(s, "rolling back to " + (arg.empty() ? std::string("the build before last_good") : arg));
    }
    if (verb == "last-good" && words.size() == 1) {
        if (snap.phase != Phase::rescue) {
            return "ok last_good=" + (snap.last_good.empty() ? std::string("(none)") : snap.last_good);
        }
        if (snap.last_good.empty()) {
            return "error no last_good build is recorded";
        }
        return answer(supervisor_.rollback_to(snap.last_good), "restarting last_good " + snap.last_good);
    }
    if (verb == "shun" && words.size() >= 2) {
        std::string reason = "cli shun";
        for (std::size_t i = 2; i < words.size(); ++i) {
            reason = (i == 2 ? "" : reason + " ") + words[i];
        }
        return answer(supervisor_.shun(arg, reason), "shunned " + arg);
    }
    if (verb == "unshun" && words.size() == 2) {
        return answer(supervisor_.unshun(arg), "unshunned " + arg);
    }
    if (verb == "reload" && words.size() == 1) {
        return answer(supervisor_.start(), "the record read again");
    }
    if (verb == "rescue" && words.size() == 1) {
        return answer(supervisor_.enter_rescue("operator opened rescue"), "rescue");
    }
    return "error unknown request '" + request + "'";
}

Status ControlChannel::open(const std::string& root) {
    platform::Listener l;
    if (Status s = platform::Listener::listen(control_endpoint(root), l); !s.ok()) {
        return s;
    }
    return attach(std::move(l));
}

Status ControlChannel::attach(platform::Listener&& listener) {
    listener_ = std::move(listener);
    // A channel it cannot serve is not opened: a client would connect and wait for an answer that never comes (on
    // Windows, where a waiting accept is not wired yet). With none, the verbs work on the record.
    platform::Handle first;
    bool got = false;
    if (Status s = listener_.accept_ready(first, got); !s.ok()) {
        listener_.close();
        return s;
    }
    if (got) {
        pending_ = std::move(first);
    }
    open_ = true;
    return Status{};
}

void ControlChannel::serve(Daemon& daemon) {
    for (int i = 0; open_ && i < kRequestsPerFrame; ++i) {
        platform::Handle conn;
        if (pending_.valid()) {
            conn = std::move(pending_);
        } else {
            bool got = false;
            if (!listener_.accept_ready(conn, got).ok() || !got) {
                return;
            }
        }
        std::string line;
        char buf[256];
        while (line.find('\n') == std::string::npos && line.size() < 4096) {
            std::size_t n = 0;
            if (!platform::read_some_timeout(conn, buf, sizeof buf, kRequestMs, n).ok() || n == 0) {
                break;
            }
            line.append(buf, n);
        }
        line = line.substr(0, line.find('\n'));
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::string reply = daemon.control(line) + "\n";
        (void)platform::write_all_timeout(conn, reply.data(), reply.size(), kRequestMs);
    }
}

void Daemon::mark_good(std::int64_t now) {
    const std::string dir = options_.root + "/cores/" + options_.core_id;
    if (!options_.core_id.empty() && platform::directory_exists(dir)) {
        const platform::Status s = boot::mark_good(options_.root, options_.core_id);
        if (!s.ok()) {
            if (s.code != platform::Code::busy) {
                note("good mark", s);
                mark_retry_ms_ = now + 1000;
                if (observer_ != nullptr) {
                    observer_->on_daemon("mark_retry");
                }
            }
            return;
        }
    }
    marked_ = true;
    if (observer_ != nullptr) {
        observer_->on_daemon("mark");
    }
}

Status acquire_supervisor_lock(const std::string& root, platform::Lock& out_lock, int wait_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms < 0 ? 0 : wait_ms);
    platform::Status ls;
    for (;;) {
        ls = platform::Lock::try_acquire(root + "/supervisor.lock", out_lock);
        if (ls.code != platform::Code::busy || std::chrono::steady_clock::now() >= deadline) {
            return ls;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

}  // namespace nexus::core::supervisor
