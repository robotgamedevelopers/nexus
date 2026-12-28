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
//   - Grok and Antigravity are told on the live session, as v1 tells it (drivers/rpc/nexus_rpc/backends.py
//     acp_select): a session/set_config_option carrying the listed option's configId and the choice, ahead of the
//     prompt that needs it. When the session lists no model option, the model goes by session/set_model instead
//     (backends.py:2350). An alpha model the session does not list, while it runs one of that family, names the
//     session's own model: nothing is sent. An effort the session does not offer, or no effort option at all, goes
//     back with v1's refusal in the conversation (v1 fails the turn with it); a refused set goes back the same way,
//     as Claude's does. One put back to the harness's default ends the idle driver instead: v1 never sends the
//     default to an ACP session either, so the next driver starts on it.
//   - Muse is given its model by session/setModel, ahead of the prompt that needs it (muse_host.cpp), and its effort as
//     turn/start's reasoningEffort (backends.py muse_prompt).
// A driver is never ended for a setting while a child agent, or a turn Claude began itself, runs in it: the setting waits
// for the first turn without one.
#include "sessions.h"

#include "json.h"

#include <algorithm>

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
    // Back to the harness's default, which no tell undoes (above): the idle driver ends and the next starts on it.
    const auto& cfg = rt.snap.config;
    return (!rt.settings.model.empty() && cfg.model.empty()) || (!rt.settings.effort.empty() && cfg.effort.empty());
}

Status DriverSessionManager::apply_settings(Runtime& rt) {
    if (!rt.proc || !rt.snap.driver_alive || rt.snap.open_turn != 0 || rt.closing_since_ms) return Status::ok();
    auto& cfg = rt.snap.config;
    auto& used = rt.settings;
    if (used.model == cfg.model && used.effort == cfg.effort) return Status::ok();
    // Idle, and Claude in no turn of its own: nothing is cut, and none is owed a notice (start_gate.cpp asks the same).
    if (setting_needs_new_driver(rt) && rt.snap.child_count == 0 && !rt.adapter->own_turn_running()) {
        stop_for_wall_change(rt);
        return Status::ok();
    }
    // One going back to its default waits for the fresh driver; the other is told now.
    bool tell_model = used.model != cfg.model && !cfg.model.empty();
    bool tell_effort = used.effort != cfg.effort && !cfg.effort.empty();
    if (cfg.harness == Harness::Claude) {
        if (tell_model) {
            const std::string id = "model-" + std::to_string(rt.next_req_id++);
            JsonValue::Object request;
            request["subtype"] = "set_model";
            request["model"] = cfg.model;
            if (const Status ws = rt.proc->write_line(claude_control(id, std::move(request))); !ws.is_ok()) return ws;
            used.asked[id] = Runtime::Settings::Asked{true, used.model, cfg.model};
            used.turn_changed = Runtime::Settings::Asked{true, used.model, cfg.model};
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
    if (cfg.harness == Harness::Grok || cfg.harness == Harness::Antigravity) {
        const char* name = cfg.harness == Harness::Grok ? "Grok" : "Antigravity";
        const std::string& sid = rt.snap.vendor_session_id;
        if ((tell_model || tell_effort) && sid.empty()) return Status::ok();  // its session is not open yet
        if (tell_model) {
            if (const auto opt = rt.adapter->acp_model_option()) {
                const bool alpha = std::all_of(cfg.model.begin(), cfg.model.end(), [](char c) {
                    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
                });
                const bool listed =
                    std::find(opt->offered.begin(), opt->offered.end(), cfg.model) != opt->offered.end();
                if (!(alpha && !listed && opt->current.rfind(cfg.model + "-", 0) == 0)) {
                    const std::string id = std::to_string(rt.next_req_id);
                    if (Status ws = rt.proc->write_line(
                            rt.adapter->encode_acp_set_config(rt.next_req_id, sid, opt->id, cfg.model));
                        !ws.is_ok())
                        return ws;
                    used.asked[id] = Runtime::Settings::Asked{true, used.model, cfg.model};
                    ++rt.next_req_id;
                }
            } else {
                const std::string id = std::to_string(rt.next_req_id);
                if (Status ws =
                        rt.proc->write_line(rt.adapter->encode_acp_set_model(rt.next_req_id, sid, cfg.model));
                    !ws.is_ok())
                    return ws;
                used.asked[id] = Runtime::Settings::Asked{true, used.model, cfg.model};
                ++rt.next_req_id;
            }
        }
        if (tell_effort) {
            const auto opt = rt.adapter->acp_effort_option();
            const bool listed =
                opt && (opt->offered.empty() ||
                        std::find(opt->offered.begin(), opt->offered.end(), cfg.effort) != opt->offered.end());
            if (listed) {
                const std::string id = std::to_string(rt.next_req_id);
                if (Status ws = rt.proc->write_line(
                        rt.adapter->encode_acp_set_config(rt.next_req_id, sid, opt->id, cfg.effort));
                    !ws.is_ok())
                    return ws;
                used.asked[id] = Runtime::Settings::Asked{false, used.effort, cfg.effort};
                ++rt.next_req_id;
            } else {
                // v1 fails the turn with this (acp_select); before any turn is open, the choice goes back instead.
                const std::string chosen = cfg.effort;
                const std::string whose = cfg.model.empty() ? "this model" : cfg.model;
                cfg.effort.clear();
                if (rt.adapter) rt.adapter->set_parent_model_effort(cfg.model, cfg.effort);
                std::string levels;
                if (opt) {
                    for (const auto& lv : opt->offered) levels += (levels.empty() ? "" : ", ") + lv;
                }
                const std::string why = opt ? (std::string(name) + " offers " + levels + " effort for " + whose +
                                               ", not " + chosen + ".")
                                            : (std::string(name) + " has no effort levels for " + whose +
                                               "; it runs at the model's own.");
                (void)append_mid_turn_notice(cfg.session_id, why);
                tell_effort = false;
            }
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
    if (!asked.empty() && line.find("control_response") == std::string_view::npos &&
        (rt.snap.config.harness == Harness::Grok || rt.snap.config.harness == Harness::Antigravity)) {
        JsonValue doc;
        if (!parse_json(line, doc, proto::kMaxVendorLineBytes).is_ok() || !doc.is_object()) return false;
        const auto id = doc.get_u64("id");
        if (!id) return false;
        const auto it = asked.find(std::to_string(*id));
        if (it == asked.end()) return false;
        const auto was = std::move(it->second);
        asked.erase(it);
        const char* name = rt.snap.config.harness == Harness::Grok ? "Grok" : "Antigravity";
        if (const JsonValue* err = doc.get("error")) {
            // Refused: the driver runs on with what it had, and the session says that, as Claude's refusal does.
            auto& cfg = rt.snap.config;
            std::string& used = was.model ? rt.settings.model : rt.settings.effort;
            std::string& chosen = was.model ? cfg.model : cfg.effort;
            for (auto& pending : asked) {
                if (pending.second.model == was.model && pending.second.before == was.chosen)
                    pending.second.before = was.before;
            }
            if (used == was.chosen) used = was.before;
            if (chosen == was.chosen) chosen = was.before;
            if (rt.adapter) rt.adapter->set_parent_model_effort(cfg.model, cfg.effort);
            (void)append_mid_turn_notice(
                cfg.session_id, std::string(name) + " did not take the " + (was.model ? "model" : "effort") + " " +
                                    was.chosen + ": " + err->get_str("message").value_or("no reason given") +
                                    "; it stays as it was");
            return true;
        }
        if (const JsonValue* result = doc.get("result");
            result && result->is_object() && rt.adapter) {
            if (const JsonValue* cfgs = result->get("configOptions"); cfgs && cfgs->as_array()) {
                rt.adapter->apply_acp_config_options(*cfgs);
            }
        }
        return true;
    }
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
