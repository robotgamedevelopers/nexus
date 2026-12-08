// nexus core: the daemon, `core run`. See daemon.h.
#include "supervisor/daemon.h"

#include <utility>
#include <vector>

namespace nexus::core::supervisor {

Daemon::Daemon(DaemonOptions options, Supervisor& supervisor, AppPeer& peer, rescue::DisplayRuntime& runtime,
               boot::Clock& clock, std::FILE* log, DaemonObserver* observer)
    : options_(std::move(options)),
      supervisor_(supervisor),
      peer_(peer),
      runtime_(runtime),
      clock_(clock),
      log_(log),
      observer_(observer) {}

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
    }
    const std::int64_t now = clock_.now_ms();
    if (!marked_ && now >= started_ms_ && now - started_ms_ >= options_.mark_after_ms) {
        mark_good();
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
