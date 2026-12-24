// The person's choice of a session's model or effort (v1.0.80 src/sync/hub.cpp Hub::set, the SetModel and SetEffort
// actions). v1's driver uses it from the next turn on. Here Codex's and Muse's next turn carries it; a running Claude,
// Grok or Antigravity learns it only when its driver next starts, and none is told to go back to its default, as after
// a typed /model
// (tests/take_queue_test.cpp --running-claude, expected to fail until the driver is told). It prints nothing in the conversation (Glenn, 2026-11-30: "I don't want the model
// change stuff printing"), and an empty one is the harness's default. Whether the text is one a setting may have is the
// game's (scripts/policy/session_settings.star), asked before this.
#include "sessions.h"

#include <utility>

namespace nexus::app::drivers {

Status DriverSessionManager::set_model_or_effort(const std::string& session_id, bool model, std::string_view text) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    auto& cfg = rt.snap.config;
    std::string& setting = model ? cfg.model : cfg.effort;
    std::string next = scrub_text(text);
    if (setting == next) return Status::ok();
    std::swap(setting, next);
    const Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) {
        std::swap(setting, next);
        return ps;
    }
    if (rt.adapter) rt.adapter->set_parent_model_effort(cfg.model, cfg.effort);
    log_line("nexus drivers[" + session_id + "]: model: " + (cfg.model.empty() ? "default" : cfg.model) + ", effort " +
             (cfg.effort.empty() ? "default" : cfg.effort));
    return Status::ok();
}

} // namespace nexus::app::drivers
