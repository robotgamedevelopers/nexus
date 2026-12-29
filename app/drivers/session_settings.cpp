// The person's choice of a session's model or effort (v1.0.80 src/sync/hub.cpp Hub::set, the SetModel and SetEffort
// actions), and how the driver that runs learns it: from its next turn on, before that turn's prompt.
//
// The choice prints nothing in the conversation (Glenn, 2026-11-30: "I don't want the model change stuff printing"), and
// an empty one is the harness's default. Whether the text is one a setting may have is the game's
// (scripts/policy/session_settings.star), asked before this.
//
// The driver, at its next turn's open (apply_settings), as v1:
//   - Codex's turn carries both; nothing more is needed.
//   - Claude is told by a control request ahead of the prompt (drivers/claude/src/driver.ts apply). What it refuses goes
//     back to what it was, and the conversation says so; so does a model it takes and then has no such model of, which
//     fails the turn (driver.ts revertTo).
//   - One put back to the harness's default, which v1's server has no way to tell a driver, ends the idle driver: the next starts on the
//     defaults, in the same conversation (src/server/supervisor.cpp Supervisor::retire).
//   - Grok and Antigravity are never given a model or an effort in v2, at their start or later: v1 set both on the
//     session through the options the harness lists (drivers/rpc/nexus_rpc/backends.py acp_select). Until the adapter
//     does (roadmap row 1.16), the choice is kept and shown, and does not reach them.
//   - Muse is given its model by session/setModel, ahead of the prompt that needs it (muse_host.cpp), and its effort as
//     turn/start's reasoningEffort (backends.py muse_prompt).
// A driver is never ended for a setting while a child agent, or a turn Claude began itself, runs in it: the setting waits
// for the first turn without one.
#include "sessions.h"

#include "json.h"

#include <utility>

namespace nexus::app::drivers {

Status DriverSessionManager::set_model_or_effort(const std::string& session_id, bool model, std::string_view text) {
    return model ? set_model_and_effort(session_id, text, std::nullopt) : set_model_and_effort(session_id, std::nullopt, text);
}

Status DriverSessionManager::set_model_and_effort(const std::string& session_id, std::optional<std::string_view> model,
                                                  std::optional<std::string_view> effort) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    auto& cfg = rt.snap.config;
    // On its way to another harness, a choice is that one's (session_account.cpp).
    const bool next = rt.snap.harness_changes();
    std::string& its_model = next ? rt.snap.next_account->model : cfg.model;
    std::string& its_effort = next ? rt.snap.next_account->effort : cfg.effort;
    std::string next_model = model ? scrub_text(*model) : its_model;
    std::string next_effort = effort ? scrub_text(*effort) : its_effort;
    if (its_model == next_model && its_effort == next_effort) return Status::ok();
    std::swap(its_model, next_model);
    std::swap(its_effort, next_effort);
    // Another model is what a model's limit waits for: the request goes on with it at the next poll.
    const auto limit = rt.snap.limit;
    if (limit.of_model && its_model != next_model) (void)release_limit(rt.snap);
    const Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) {
        rt.snap.limit = limit;
        std::swap(its_model, next_model);
        std::swap(its_effort, next_effort);
        return ps;
    }
    if (rt.adapter && !next) rt.adapter->set_parent_model_effort(cfg.model, cfg.effort);
    log_line("nexus drivers[" + session_id + "]: model: " + (rt.snap.shown_model().empty() ? "default" : rt.snap.shown_model()) +
             ", effort " + (rt.snap.shown_effort().empty() ? "default" : rt.snap.shown_effort()));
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
    if (Status as = apply_next_account(rt, last_now_ms_); !as.is_ok()) return as;
    if (!rt.proc || !rt.snap.driver_alive || rt.snap.open_turn != 0 || rt.closing_since_ms) return Status::ok();
    const auto& cfg = rt.snap.config;
    auto& used = rt.settings;
    // With no model chosen Claude runs on the first it offers: a driver started before that was known, or on another, is
    // told now, once (v1 catalog.ts modelAfterStart).
    const std::string wanted = cfg.harness == Harness::Claude ? model_given(rt) : std::string();
    const bool learned = used.model.empty() && cfg.model.empty() && !wanted.empty() && wanted != used.given;
    if (used.model == cfg.model && used.effort == cfg.effort && !learned) return Status::ok();
    // Retire only when Claude has finished handing over its output (start_gate.cpp asks the same).
    if (setting_needs_new_driver(rt) && rt.snap.child_count == 0 && !rt.adapter->settings_restart_waits(last_now_ms_)) {
        stop_for_wall_change(rt);
        return Status::ok();
    }
    // One going back to its default waits for the fresh driver; the other is told now.
    const bool tell_model = used.model != cfg.model && !cfg.model.empty();
    const bool tell_effort = used.effort != cfg.effort && !cfg.effort.empty();
    if (cfg.harness == Harness::Claude) {
        if (tell_model || learned) {
            const std::string id = "model-" + std::to_string(rt.next_req_id++);
            JsonValue::Object request;
            request["subtype"] = "set_model";
            request["model"] = wanted;
            if (const Status ws = rt.proc->write_line(claude_control(id, std::move(request))); !ws.is_ok()) return ws;
            used.given = wanted;
            if (tell_model) {
                used.asked[id] = Runtime::Settings::Asked{true, used.model, cfg.model};
                used.turn_changed = Runtime::Settings::Asked{true, used.model, cfg.model};
            }
        }
        if (tell_effort) {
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
    if (tell_model) used.model = cfg.model;
    if (tell_effort) used.effort = cfg.effort;
    return Status::ok();
}

void DriverSessionManager::model_of_turn_is_none(Runtime& rt) {
    // The model this turn changed to cannot run: the one before comes back from the next turn, which tells the driver.
    if (!rt.settings.turn_changed) return;
    const auto was = std::move(*rt.settings.turn_changed);
    rt.settings.turn_changed.reset();
    auto& cfg = rt.snap.config;
    if (cfg.model != was.chosen) return;        // the person has chosen anew
    cfg.model = was.before;
    if (rt.adapter) rt.adapter->set_parent_model_effort(cfg.model, cfg.effort);
    (void)append_mid_turn_notice(cfg.session_id, "Claude has no such model (" + was.chosen + "); the model goes back to " +
                                                     (was.before.empty() ? "Claude's default" : was.before) +
                                                     " from the next turn");
}

bool DriverSessionManager::settings_answered(Runtime& rt, std::string_view line) {
    if (rt.settings.turn_changed && line.find("\"model_not_found\"") != std::string_view::npos) {
        JsonValue said;
        if (parse_json(line, said, proto::kMaxVendorLineBytes).is_ok() && said.is_object() &&
            said.get_str("type").value_or("") == "assistant" && said.get_str("error").value_or("") == "model_not_found" &&
            said.get_str("parent_tool_use_id").value_or("").empty())      // a child agent's model is not the session's
            model_of_turn_is_none(rt);
        return false;       // the turn's own line still
    }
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
    if (was.model) rt.settings.turn_changed.reset();
    // A later choice still unanswered goes back past this one, never to it.
    for (auto& [id, later] : asked) {
        if (later.model == was.model && later.before == was.chosen) later.before = was.before;
    }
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
