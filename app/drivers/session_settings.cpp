// The person's choice of a session's model or effort (v1.0.80 src/sync/hub.cpp Hub::set, the SetModel and SetEffort
// actions), and how the driver that runs learns it: from its next turn on, before that turn's prompt.
//
// The choice prints nothing in the conversation (Glenn, 2026-11-30: "I don't want the model change stuff printing"), and
// an empty one is the harness's default. Whether the text is one a setting may have is the game's
// (scripts/policy/session_settings.star), asked before this.
//
// The driver, at its next turn's open (apply_settings), as v1:
//   - Codex's and Muse's turn carries both; nothing more is needed.
//   - Claude is told by a control request ahead of the prompt (drivers/claude/src/driver.ts apply). What it refuses goes
//     back to what it was, and the conversation says so.
//   - One put back to the harness's default, which no harness can be told, ends the idle driver: the next starts on the
//     defaults, in the same conversation (src/server/supervisor.cpp Supervisor::retire).
//   - Grok and Antigravity are never given a model or an effort in v2, at their start or later: v1 set both on the
//     session through the options the harness lists (drivers/rpc/nexus_rpc/backends.py acp_select). Until the adapter
//     does (roadmap row 1.16), the choice is kept and shown, and does not reach them.
// A driver is never ended for a setting while a child agent runs in it: the setting waits for the first turn without one.
#include "sessions.h"

#include "json.h"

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
    const auto previous_limit = rt.snap.model_limit;
    const auto previous_queue = limit_holds(rt.snap) ? rt.snap.queue : decltype(rt.snap.queue){};
    const bool was_down = rt.snap.driver_down;
    const bool chosen = model && take_model_choice(rt);
    const Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) {
        std::swap(setting, next);
        rt.snap.model_limit = previous_limit;
        if (chosen) rt.snap.queue = previous_queue;
        rt.snap.driver_down = was_down;
        return ps;
    }
    if (rt.adapter) rt.adapter->set_parent_model_effort(cfg.model, cfg.effort);
    log_line("nexus drivers[" + session_id + "]: model: " + (cfg.model.empty() ? "default" : cfg.model) + ", effort " +
             (cfg.effort.empty() ? "default" : cfg.effort));
    if (chosen) go_on_after_choice(session_id, rt);
    return Status::ok();
}

namespace {

std::string claude_control(const std::string& id, JsonValue::Object request) {
    JsonValue::Object root;
    root["type"] = "control_request";
    root["request_id"] = id;
    root["request"] = JsonValue(std::move(request));
    return JsonValue(std::move(root)).dump();
}

} // namespace

bool DriverSessionManager::setting_needs_new_driver(const Runtime& rt) {
    const auto& cfg = rt.snap.config;
    if (cfg.harness == Harness::Grok || cfg.harness == Harness::Antigravity) return false;  // never given either
    return (!rt.settings.model.empty() && cfg.model.empty()) || (!rt.settings.effort.empty() && cfg.effort.empty());
}

Status DriverSessionManager::apply_settings(Runtime& rt) {
    if (!rt.proc || !rt.snap.driver_alive || rt.snap.open_turn != 0 || rt.closing_since_ms) return Status::ok();
    const auto& cfg = rt.snap.config;
    auto& used = rt.settings;
    if (used.model == cfg.model && used.effort == cfg.effort) return Status::ok();
    if (setting_needs_new_driver(rt)) {
        if (rt.snap.child_count == 0) stop_for_wall_change(rt);     // idle: nothing is cut, and none is owed a notice
        return Status::ok();
    }
    if (cfg.harness == Harness::Claude) {
        if (used.model != cfg.model) {
            const std::string id = "model-" + std::to_string(rt.next_req_id++);
            JsonValue::Object request;
            request["subtype"] = "set_model";
            request["model"] = cfg.model;
            if (const Status ws = rt.proc->write_line(claude_control(id, std::move(request))); !ws.is_ok()) return ws;
            used.asked[id] = Runtime::Settings::Asked{true, used.model, cfg.model};
        }
        if (used.effort != cfg.effort) {
            const std::string id = "effort-" + std::to_string(rt.next_req_id++);
            JsonValue::Object settings;
            settings["effortLevel"] = cfg.effort;
            JsonValue::Object request;
            request["subtype"] = "apply_flag_settings";
            request["settings"] = JsonValue(std::move(settings));
            if (const Status ws = rt.proc->write_line(claude_control(id, std::move(request))); !ws.is_ok()) return ws;
            used.asked[id] = Runtime::Settings::Asked{false, used.effort, cfg.effort};
        }
    }
    used.model = cfg.model;
    used.effort = cfg.effort;
    return Status::ok();
}

bool DriverSessionManager::settings_answered(Runtime& rt, std::string_view line) {
    auto& asked = rt.settings.asked;
    if (asked.empty() || line.find("control_response") == std::string_view::npos) return false;
    JsonValue doc;
    if (!parse_json(line, doc, proto::kMaxVendorLineBytes).is_ok() || !doc.is_object() ||
        doc.get_str("type").value_or("") != "control_response") return false;
    const JsonValue* response = doc.get("response");
    if (response == nullptr) return false;
    const auto it = asked.find(response->get_str("request_id").value_or(""));
    if (it == asked.end()) return false;
    const auto was = std::move(it->second);
    asked.erase(it);
    if (response->get_str("subtype").value_or("") != "error") return true;
    // Refused: the driver runs on with what it had, and the session says that again, unless the person has chosen anew.
    auto& cfg = rt.snap.config;
    std::string& used = was.model ? rt.settings.model : rt.settings.effort;
    std::string& chosen = was.model ? cfg.model : cfg.effort;
    if (used == was.chosen) used = was.before;
    if (chosen == was.chosen) chosen = was.before;
    if (rt.adapter) rt.adapter->set_parent_model_effort(cfg.model, cfg.effort);
    const std::string name = was.model ? "model" : "effort";
    (void)append_mid_turn_notice(cfg.session_id, "Claude did not take the " + name + " " + was.chosen + ": " +
                                                     response->get_str("error").value_or("no reason given") + "; the " +
                                                     name + " stays as it was");
    return true;
}

} // namespace nexus::app::drivers
