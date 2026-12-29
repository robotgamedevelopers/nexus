// nexus core: the daemon, `core run`. See daemon.h.
#include "supervisor/daemon.h"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <thread>

#include <utility>
#include <vector>

#include "interface/interface.h"
#include "record/record.h"

namespace nexus::core::supervisor {

namespace {

// A shell that ends is started again at most this often while rescue shows.
constexpr std::int64_t kShellRestartMs = 1000;

// Swap row 3.10: the longest a queued swap asks a server that refuses its drain as busy, as v1.0.80's handover waited
// (src/server/handover.h:69, kDrainWaitMs = kDrainMs + 30 s). Past it, or at once when the server says its drain was
// withdrawn (interface::kDrainWithdrawn), the swap is deferred: given up, nothing cut, the running build kept.
constexpr std::int64_t kDrainWaitMs = 10 * 60 * 1000 + 30'000;

// How long a control client has to send its request line, and the most clients answered in one frame.
constexpr int kRequestMs = 200;
constexpr int kRequestsPerFrame = 4;
constexpr std::size_t kRequestLimit = 4096;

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
        case Phase::refused:
            return "refused";
    }
    return "stopped";
}

std::string answer(const platform::Status& s, const std::string& ok_text) {
    return s.ok() ? "ok " + ok_text : "error " + s.what;
}

}  // namespace

Daemon::Daemon(DaemonOptions options, Supervisor& supervisor, AppPeer& peer, rescue::DisplayRuntime& runtime,
               boot::Clock& clock, std::FILE* log, DaemonObserver* observer, rescue::RescueTerminal* terminal)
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
    take_queued_swap(now);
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

void Daemon::take_queued_swap(std::int64_t now) {
    const Phase phase = supervisor_.snapshot().phase;
    if (now < queue_retry_ms_ || (phase != Phase::running && phase != Phase::rescue && phase != Phase::refused)) {
        return;
    }
    const std::string claimed = options_.root + "/swap.inflight";
    if (!queued_swap_dispatched_) {
        std::string text;
        Status s = platform::read_file(claimed, 256, text);
        if (s.code == platform::Code::not_found) {
            // Only the supervisor-lock owner can claim requests. A later pending
            // request can be published independently of this claim.
            const std::string pending = options_.root + "/swap.next";
            std::error_code error;
            std::filesystem::rename(std::filesystem::u8path(pending), std::filesystem::u8path(claimed), error);
            if (error) {
                if (error != std::errc::no_such_file_or_directory) {
                    note("claim queued swap", {platform::Code::os, error.value(), error.message()});
                }
                // Avoid a file open and rename on every frame while idle.
                queue_retry_ms_ = now + 1000;
                return;
            }
            s = platform::read_file(claimed, 256, text);
        }
        std::string id;
        if (s.ok()) {
            id = text.substr(0, text.find('\n'));
            s = supervisor_.swap(id);
            if (s.ok()) {
                queued_swap_dispatched_ = true;
                queue_refused_since_ms_ = -1;
                return;
            }
        }
        note("queued swap", s);
        const bool withdrawn = s.code == platform::Code::busy && s.what.find(interface::kDrainWithdrawn) != std::string::npos;
        // A window that holds the person's files is waited for as long as it does: he sends them, or takes them away.
        const bool window_holds = s.code == platform::Code::busy && s.what.find(interface::kWindowHolds) != std::string::npos;
        if (window_holds) queue_refused_since_ms_ = -1;
        else if (s.code == platform::Code::busy && !withdrawn && queue_refused_since_ms_ < 0) queue_refused_since_ms_ = now;
        const bool waited_out = s.code == platform::Code::busy && queue_refused_since_ms_ >= 0 &&
                                now - queue_refused_since_ms_ >= kDrainWaitMs;
        if (withdrawn || waited_out) {
            note("queued swap deferred, nothing cut",
                 {s.code, s.os_error, withdrawn ? s.what : "the server refused its drain for " +
                                                               std::to_string(kDrainWaitMs / 1000) + " s: " + s.what});
        } else if (s.code != platform::Code::invalid && s.code != platform::Code::not_found &&
                   s.code != platform::Code::exists && s.code != platform::Code::too_long &&
                   !supervisor_.is_shunned(id)) {
            queue_retry_ms_ = now + 1000;
            return;
        }
        queue_refused_since_ms_ = -1;
        queued_swap_dispatched_ = true;
    }
    // Returning to idle after dispatch means the swap has finished. If the
    // daemon exits before then, its successor can retry the claim.
    // Package collection reads the record before the queue. Keep the claim
    // until any collector with an older record snapshot finishes.
    platform::Lock place_lock;
    const Status locked = platform::Lock::try_acquire(options_.root + "/apps/place.lock", place_lock);
    if (locked.code == platform::Code::busy) {
        return;
    }
    if (!locked.ok() && locked.code != platform::Code::not_found) {
        note("retire queued swap", locked);
        queue_retry_ms_ = now + 1000;
        return;
    }
    const Status removed = platform::remove_file(claimed);
    if (removed.ok() || removed.code == platform::Code::not_found) {
        queued_swap_dispatched_ = false;
    } else {
        note("retire queued swap", removed);
        queue_retry_ms_ = now + 1000;
    }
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
               " shun_count=" + std::to_string(snap.shun_count) +
               (snap.opening_ms != 0 ? " opening_s=" + std::to_string(snap.opening_ms / 1000) : std::string()) +
               (snap.phase == Phase::refused ? " reason=" + snap.rescue_reason : std::string());
    }
    if (verb == "swap" && words.size() == 2) {
        return answer(supervisor_.swap(arg), "swapping to " + arg + ": its check, then probation");
    }
    if (verb == "rollback" && words.size() <= 2) {
        const Status s = supervisor_.rollback_to(arg);
        return answer(s, "rolling back to " + (arg.empty() ? std::string("the build before last_good") : arg));
    }
    if (verb == "last-good" && words.size() == 1) {
        if (snap.phase != Phase::rescue && snap.phase != Phase::refused) {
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
    if (verb == "reset-record" && words.size() == 1) {
        std::vector<std::string> kept;
        if (const Status s = record::reset_storage(options_.root, kept); !s.ok()) {
            return answer(s, "");
        }
        if (const Status s = supervisor_.start(); !s.ok()) {
            return answer(s, "");
        }
        std::string reply = "ok the record is reset: no last_good; place an application (core place-app)";
        for (const std::string& path : kept) {
            reply += "\nkept " + path;
        }
        return reply;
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
    // Prime the listener and retain any client that connected during setup.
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
        while (line.find('\n') == std::string::npos && line.size() < kRequestLimit) {
            std::size_t n = 0;
            const std::size_t size = std::min(sizeof buf, kRequestLimit - line.size());
            if (!platform::read_some_timeout(conn, buf, size, kRequestMs, n).ok() || n == 0) {
                break;
            }
            line.append(buf, n);
        }
        const std::size_t newline = line.find('\n');
        if (newline == std::string::npos) {
            continue;
        }
        line.resize(newline);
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
