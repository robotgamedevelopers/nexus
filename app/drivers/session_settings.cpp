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
//     prompt that needs it. The model goes first and the effort is judged by the model's answer, then told too;
//     v1 sends the effort again after every model change. When the session lists no model option, the model goes
//     by session/set_model instead (backends.py:2350). An alpha model the session does not list, while it runs one
//     of that family, names the session's own model: nothing is sent. An effort the session does not offer, or no
//     effort option at all, goes back to the effort in use with v1's refusal in the conversation (v1 fails the turn
//     with it); a refused or unanswered set goes back the same way, as Claude's does. The prompt waits for the
//     answers in unsent_prompt, up to 45 s as Muse's model does (muse_host.cpp). One put back to the harness's
//     default ends the idle driver instead: v1 never sends the default to an ACP session either, so the next
//     driver starts on it.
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
    // What a model's limit cut goes on with it at the next poll.
    const auto limit = rt.snap.limit;
    if (its_model != next_model) model_chosen(rt.snap);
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
    // Back to the harness's default, which no tell undoes (above): the idle driver ends and the next starts on it.
    const auto& cfg = rt.snap.config;
    return (!rt.settings.model.empty() && cfg.model.empty()) || (!rt.settings.effort.empty() && cfg.effort.empty());
}

bool DriverSessionManager::own_turn_before_new_driver(const Runtime& rt) const {
    const Harness h = rt.snap.config.harness;
    return (h == Harness::Grok || h == Harness::Antigravity) && rt.proc && rt.snap.driver_alive && rt.adapter &&
           !rt.closing_since_ms && rt.snap.open_turn == 0 && rt.snap.child_count == 0 && setting_needs_new_driver(rt) &&
           (rt.adapter->own_turn_running() || !rt.adapter->held_own_turn_lines().empty());
}

// A setting goes before the prompt it is for: one that cannot be written leaves the prompt unwritten too.
Status DriverSessionManager::write_setting(Runtime& rt, const std::string& line) {
    Status ws = rt.proc->write_line(line);
    if (!ws.is_ok()) rt.prompt_unwritten = true;
    return ws;
}

Status DriverSessionManager::apply_settings(Runtime& rt) {
    if (Status as = apply_next_account(rt, last_now_ms_); !as.is_ok()) return as;
    if (!rt.proc || !rt.snap.driver_alive || rt.closing_since_ms) return Status::ok();
    // The open turn's own prompt still waits for a setting the harness's own turn held back: it goes from
    // push_pending_steers when that turn has ended. Any other open turn already had its setting.
    const bool unbegun_acp = rt.snap.open_turn != 0 && !rt.unsent_prompt.empty() && !opener_waits(rt) &&
                             (rt.snap.config.harness == Harness::Grok || rt.snap.config.harness == Harness::Antigravity);
    if (rt.snap.open_turn != 0 && !unbegun_acp) return Status::ok();
    // A saved conversation still loading names its session already, but its options have not arrived: a set sent
    // now would judge the effort by no levels, or tell a session not yet open. Grok and Antigravity settings wait
    // for the boot; the other harnesses keep the earlier behavior and mark the choice taken during it.
    if (rt.codex_boot != Runtime::CodexBoot::Ready &&
        (rt.snap.config.harness == Harness::Grok || rt.snap.config.harness == Harness::Antigravity))
        return Status::ok();
    auto& cfg = rt.snap.config;
    auto& used = rt.settings;
    // Nothing is told into a turn Grok or Antigravity runs itself: that turn ends first, with begun_turn 0, and its
    // end returns before lifting the open turn's wait (grok_own_turn.cpp). The setting goes from push_pending_steers
    // when that turn has ended instead.
    if (!unbegun_acp) used.opened_on = {cfg.model, cfg.effort};
    const Runtime::Settings::Choice& on = used.opened_on;
    if ((cfg.harness == Harness::Grok || cfg.harness == Harness::Antigravity) && rt.adapter &&
        rt.adapter->own_turn_running()) {
        used.held_back = used.model != on.model || used.effort != on.effort;
        return Status::ok();
    }
    used.held_back = false;
    // With no model chosen Claude runs on the first it offers: a driver started before that was known, or on another, is
    // told now, once (v1 catalog.ts modelAfterStart).
    const std::string wanted = cfg.harness == Harness::Claude ? model_given(rt) : std::string();
    const bool learned = used.model.empty() && cfg.model.empty() && !wanted.empty() && wanted != used.given;
    if (used.model == on.model && used.effort == on.effort && !learned) return Status::ok();
    // Retire only when Claude has finished handing over its output (start_gate.cpp asks the same).
    // The open turn is not ended for it: its fresh driver waits for the next turn.
    if (!unbegun_acp && setting_needs_new_driver(rt) && rt.snap.child_count == 0 && !rt.adapter->settings_restart_waits(last_now_ms_)) {
        stop_for_wall_change(rt);
        return Status::ok();
    }
    // One going back to its default waits for the fresh driver; the other is told now.
    bool tell_model = used.model != on.model && !on.model.empty();
    bool tell_effort = used.effort != on.effort && !on.effort.empty();
    if (cfg.harness == Harness::Claude) {
        if (tell_model || learned) {
            const std::string id = "model-" + std::to_string(rt.next_req_id++);
            JsonValue::Object request;
            request["subtype"] = "set_model";
            request["model"] = wanted;
            if (const Status ws = write_setting(rt, claude_control(id, std::move(request))); !ws.is_ok()) return ws;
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
            if (const Status ws = write_setting(rt, claude_control(id, std::move(request))); !ws.is_ok()) return ws;
            used.asked[id] = Runtime::Settings::Asked{false, used.effort, cfg.effort, on.model};
        }
    }
    if (cfg.harness == Harness::Grok || cfg.harness == Harness::Antigravity) {
        const std::string& sid = rt.snap.vendor_session_id;
        if ((tell_model || tell_effort) && sid.empty()) return Status::ok();  // its session is not open yet
        if (tell_model) {
            if (const auto opt = rt.adapter->acp_model_option()) {
                const bool alpha = std::all_of(on.model.begin(), on.model.end(), [](char c) {
                    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
                });
                const bool listed =
                    std::find(opt->offered.begin(), opt->offered.end(), on.model) != opt->offered.end();
                if (!(alpha && !listed && opt->current.rfind(on.model + "-", 0) == 0)) {
                    const std::string id = std::to_string(rt.next_req_id);
                    if (Status ws = write_setting(rt,
                            rt.adapter->encode_acp_set_config(rt.next_req_id, sid, opt->id, on.model));
                        !ws.is_ok())
                        return ws;
                    used.asked[id] = Runtime::Settings::Asked{true, used.model, on.model};
                    ++rt.next_req_id;
                    used.model = on.model;
                }
            } else {
                const std::string id = std::to_string(rt.next_req_id);
                if (Status ws =
                        write_setting(rt, rt.adapter->encode_acp_set_model(rt.next_req_id, sid, on.model));
                    !ws.is_ok())
                    return ws;
                used.asked[id] = Runtime::Settings::Asked{true, used.model, on.model};
                ++rt.next_req_id;
                used.model = on.model;
            }
        }
        // v1 judges the effort by the model's own answer (backends.py acp_select): while the model is still
        // unanswered its levels are the old one's, so the effort waits for the model's answer (settings_answered).
        if (tell_effort && !acp_model_waiting(rt)) {
            if (Status es = tell_acp_effort(rt); !es.is_ok()) return es;
        }
        // Its 45 s begin as it is written: the turn it was for may not open here, and nothing else would end the wait.
        if (!used.asked.empty() && !used.since_ms) used.since_ms = last_now_ms_;
    } else {
        if (tell_model) used.model = cfg.model;
        if (tell_effort) used.effort = cfg.effort;
    }
    return Status::ok();
}

bool DriverSessionManager::acp_settings_wait(const Runtime& rt) {
    return (rt.snap.config.harness == Harness::Grok || rt.snap.config.harness == Harness::Antigravity) &&
           !rt.settings.asked.empty();
}

bool DriverSessionManager::opener_waits(const Runtime& rt) {
    return rt.muse_model_req != 0 || acp_settings_wait(rt);
}

bool DriverSessionManager::acp_model_waiting(const Runtime& rt) {
    for (const auto& kv : rt.settings.asked) {
        if (kv.second.model) return true;
    }
    return false;
}

Status DriverSessionManager::tell_acp_effort(Runtime& rt) {
    auto& cfg = rt.snap.config;
    auto& used = rt.settings;
    auto& on = used.opened_on;
    const char* name = cfg.harness == Harness::Grok ? "Grok" : "Antigravity";
    const std::string& sid = rt.snap.vendor_session_id;
    if (sid.empty()) return Status::ok();  // its session is not open yet
    const auto opt = rt.adapter->acp_effort_option();
    const bool listed = opt && (opt->offered.empty() ||
                                std::find(opt->offered.begin(), opt->offered.end(), on.effort) != opt->offered.end());
    if (listed) {
        const std::string id = std::to_string(rt.next_req_id);
        if (Status ws =
                write_setting(rt, rt.adapter->encode_acp_set_config(rt.next_req_id, sid, opt->id, on.effort));
            !ws.is_ok())
            return ws;
        used.asked[id] = Runtime::Settings::Asked{false, used.effort, on.effort, on.model};
        ++rt.next_req_id;
        used.effort = on.effort;
        return Status::ok();
    }
    // v1 fails the turn with this (acp_select); before any turn is open, or on the held one, the choice goes back
    // to the effort in use instead.
    const std::string chosen = on.effort;
    const std::string whose = on.model.empty() ? "this model" : on.model;
    // v1 names the session, not the harness, for Grok.
    const std::string whose_offers = cfg.harness == Harness::Grok ? "This ACP session" : name;
    // Back to the effort in use when the session still offers it; both go only when it does not (the effort in
    // use is the same unlisted one, or none was ever told: never "back" to it).
    if (!used.effort.empty() && opt &&
        std::find(opt->offered.begin(), opt->offered.end(), used.effort) != opt->offered.end()) {
        on.effort = used.effort;
    } else {
        used.effort.clear();
        on.effort.clear();
    }
    // Else the person has chosen anew, for the next turn: the same effort on another model is another choice.
    if (cfg.effort == chosen && cfg.model == on.model) cfg.effort = on.effort;
    // A model changed in the same step as its refused effort: the effort in use is what the session shows, and the
    // refused value is never told to the new model.
    if (rt.adapter) rt.adapter->set_parent_model_effort(cfg.model, cfg.effort);
    std::string levels;
    if (opt) {
        for (const auto& lv : opt->offered) levels += (levels.empty() ? "" : ", ") + lv;
    }
    const std::string why = opt ? (whose_offers + " offers " + levels + " effort for " + whose + ", not " + chosen +
                                   ".")
                                : (whose_offers + " has no effort levels for " + whose + "; it runs at the model's own.");
    (void)append_mid_turn_notice(cfg.session_id, why);
    return Status::ok();
}

// What the harness refused goes back to what it was, unless the person has chosen anew since it was asked. An effort is
// refused of a model: the same one chosen since for another model stands, however late the refusal comes.
void DriverSessionManager::take_back_choice(Runtime& rt, const Runtime::Settings::Asked& was, std::string& chosen) {
    auto& on = rt.settings.opened_on;
    if (chosen == was.chosen && (was.model || rt.snap.config.model == was.of)) chosen = was.before;
    std::string& opened = was.model ? on.model : on.effort;
    if (opened == was.chosen && (was.model || on.model == was.of)) opened = was.before;
    // An effort asked beside a model that is refused is judged of the model that stays.
    for (auto& [id, pending] : rt.settings.asked) {
        if (was.model && !pending.model && pending.of == was.chosen) pending.of = was.before;
    }
}

void DriverSessionManager::refuse_acp_setting(Runtime& rt, const Runtime::Settings::Asked& was,
                                              const std::string& message) {
    // Refused: the driver runs on with what it had, and the session says that, as Claude's refusal does.
    auto& cfg = rt.snap.config;
    std::string& used = was.model ? rt.settings.model : rt.settings.effort;
    std::string& chosen = was.model ? cfg.model : cfg.effort;
    for (auto& pending : rt.settings.asked) {
        if (pending.second.model == was.model && pending.second.before == was.chosen)
            pending.second.before = was.before;
    }
    if (used == was.chosen) used = was.before;
    take_back_choice(rt, was, chosen);
    if (rt.adapter) rt.adapter->set_parent_model_effort(cfg.model, cfg.effort);
    const char* name = rt.snap.config.harness == Harness::Grok ? "Grok" : "Antigravity";
    (void)append_mid_turn_notice(
        cfg.session_id, std::string(name) + " did not take the " + (was.model ? "model" : "effort") + " " +
                            was.chosen + ": " + message + "; it stays as it was");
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

Status DriverSessionManager::settings_answered(Runtime& rt, std::string_view line, std::uint64_t now_ms,
                                               bool& taken) {
    taken = false;
    if (rt.settings.turn_changed && line.find("\"model_not_found\"") != std::string_view::npos) {
        JsonValue said;
        if (parse_json(line, said, proto::kMaxVendorLineBytes).is_ok() && said.is_object() &&
            said.get_str("type").value_or("") == "assistant" && said.get_str("error").value_or("") == "model_not_found" &&
            said.get_str("parent_tool_use_id").value_or("").empty())      // a child agent's model is not the session's
            model_of_turn_is_none(rt);
        return Status::ok();       // the turn's own line still
    }
    auto& asked = rt.settings.asked;
    if (!asked.empty() && line.find("control_response") == std::string_view::npos &&
        (rt.snap.config.harness == Harness::Grok || rt.snap.config.harness == Harness::Antigravity)) {
        JsonValue doc;
        if (!parse_json(line, doc, proto::kMaxVendorLineBytes).is_ok() || !doc.is_object()) return Status::ok();
        // A permission request of the agent's is not one of our answers: it names a method, as ours never do.
        if (doc.get("method")) return Status::ok();
        const auto id = doc.get_u64("id");
        if (!id) return Status::ok();
        const auto it = asked.find(std::to_string(*id));
        if (it == asked.end()) return Status::ok();
        const auto was = std::move(it->second);
        asked.erase(it);
        taken = true;
        if (const JsonValue* err = doc.get("error"); err && !err->is_null()) {
            refuse_acp_setting(rt, was, err->get_str("message").value_or("no reason given"));
        } else if (const JsonValue* result = doc.get("result");
                   result && result->is_object() && rt.adapter) {
            if (const JsonValue* cfgs = result->get("configOptions"); cfgs && cfgs->as_array()) {
                rt.adapter->apply_acp_config_options(*cfgs);
            }
        }
        // The model is told first and the effort judged by its answer; v1 sends the effort again after every
        // model change, even the effort already in use: a new model may not offer it. An effort put back to the
        // default is never told (finding C): the empty effort must not go through tell_acp_effort.
        if (was.model && !rt.settings.opened_on.effort.empty() && !acp_model_waiting(rt)) {
            if (Status es = tell_acp_effort(rt); !es.is_ok()) return es;
        }
        if (asked.empty()) {
            rt.settings.since_ms.reset();
            if (rt.snap.open_turn == 0) return Status::ok();
            if (rt.unsent_prompt.empty()) {
                // Stopped while the setting was unanswered: the prompt is gone, and the answer ends the open turn.
                return end_unbegun_acp_turn(rt, "", now_ms);
            }
            // Nothing is asked any more and the prompt waits with an open turn: it leaves at once, as the
            // Muse model's answer sends it (muse_host.cpp). Else it would sit until a later line.
            return push_pending_steers(rt, now_ms);
        }
        return Status::ok();
    }
    if (asked.empty() || line.find("control_response") == std::string_view::npos) return Status::ok();
    JsonValue doc;
    if (!parse_json(line, doc, proto::kMaxVendorLineBytes).is_ok() || !doc.is_object() ||
        doc.get_str("type").value_or("") != "control_response") return Status::ok();
    const JsonValue* response = doc.get("response");
    if (response == nullptr) return Status::ok();
    const auto it = asked.find(response->get_str("request_id").value_or(""));
    if (it == asked.end()) return Status::ok();
    const auto was = std::move(it->second);
    asked.erase(it);
    taken = true;
    if (response->get_str("subtype").value_or("") != "error") return Status::ok();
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
    take_back_choice(rt, was, chosen);
    if (rt.adapter) rt.adapter->set_parent_model_effort(cfg.model, cfg.effort);
    const std::string name = was.model ? "model" : "effort";
    (void)append_mid_turn_notice(cfg.session_id, "Claude did not take the " + name + " " + was.chosen + ": " +
                                                     response->get_str("error").value_or("no reason given") + "; the " +
                                                     name + " stays as it was");
    return Status::ok();
}

// The open turn ends with its prompt never written: failed (why), or stopped before its setting answered.
// Stella's shape, as end_unbegun_muse_turn's: the unwritten prompt is taken out and given back with the terminal
// message, so a 45 s timeout or a failure returns it to the FRONT of the queue with its owner, shown already.
Status DriverSessionManager::end_unbegun_acp_turn(Runtime& rt, std::string why, std::uint64_t now_ms) {
    const auto pending = rt.settings.asked;
    rt.settings.asked.clear();
    const auto waiting_since = rt.settings.since_ms;
    rt.settings.since_ms.reset();
    const bool stopped = rt.unsent_prompt.empty();
    const std::uint64_t turn = rt.snap.open_turn;
    std::optional<SessionSnapshot::QueuedPrompt> unwritten;
    if (!stopped && turn != 0) {
        // The prompt never reached the session. Keep it in the session queue, and preserve
        // a mail prompt's original attempt so the bus does not give it again.
        if (!rt.unsent_peer_text.empty()) {
            unwritten = SessionSnapshot::QueuedPrompt{rt.unsent_peer_text, true, false, true};
            unwritten->give = rt.unsent_peer_give;
            unwritten->replay_order = rt.unsent_peer_replay_order;
        } else if (rt.snap.deferred_bus_prompt) {
            unwritten = rt.snap.deferred_bus_prompt;
        } else {
            unwritten = rt.snap.deferred_person_prompt;
        }
    }
    auto prompt = std::exchange(rt.unsent_prompt, {});
    auto peer_text = std::exchange(rt.unsent_peer_text, {});
    const auto peer_give = std::exchange(rt.unsent_peer_give, 0);
    const auto replay_order = std::exchange(rt.unsent_peer_replay_order, 0);
    auto person_prompt = std::exchange(rt.snap.deferred_person_prompt, std::nullopt);
    auto bus_prompt = std::exchange(rt.snap.deferred_bus_prompt, std::nullopt);
    if (turn == 0) return Status::ok();
    // The instructions the prompt carried go with the next one, and the notice of ended work.
    const auto ended_turn = rt.snap.ended.turn;
    const bool instructions_owed = rt.snap.instructions_owed;
    const bool instructions_carried = rt.snap.instructions_carried;
    take_back_ended_notice(rt);
    rt.snap.owe_cut_instructions();
    const bool retry_after_timeout = unwritten.has_value();
    const bool was_down = rt.snap.driver_down;
    if (retry_after_timeout) rt.snap.driver_down = true;  // keep the queue from draining before recovery is due
    Status result;
    if (stopped) {
        proto::Done done;
        done.turn = turn;
        done.outcome = proto::Outcome::Stopped;
        result = apply_driver_message(rt, done, now_ms);
    } else {
        proto::Error failed;
        failed.turn = turn;
        failed.code = proto::ErrorCode::Harness;
        failed.cause = std::move(why);
        result = apply_driver_message(rt, failed, now_ms, unwritten ? &*unwritten : nullptr);
    }
    if (!result.is_ok() && rt.snap.open_turn == turn) {
        // The terminal write did not take. Restore what was changed before its undo snapshot.
        rt.settings.asked = pending;
        rt.settings.since_ms = waiting_since;
        rt.unsent_prompt = std::move(prompt);
        rt.unsent_peer_text = std::move(peer_text);
        rt.unsent_peer_give = peer_give;
        rt.unsent_peer_replay_order = replay_order;
        rt.snap.deferred_person_prompt = std::move(person_prompt);
        rt.snap.deferred_bus_prompt = std::move(bus_prompt);
        rt.snap.ended.turn = ended_turn;
        rt.snap.instructions_owed = instructions_owed;
        rt.snap.instructions_carried = instructions_carried;
        rt.snap.driver_down = was_down;
    } else if (result.is_ok() && retry_after_timeout && mark_go_on(rt, false)) {
        owe_recovery(rt, false, now_ms);
    }
    return result;
}

void DriverSessionManager::refuse_unanswered_acp_settings(Runtime& rt, const std::string& message) {
    if (!acp_settings_wait(rt)) return;
    const auto pending = rt.settings.asked;
    rt.settings.asked.clear();
    rt.settings.since_ms.reset();  // an old start must not end a later wait at once
    for (const auto& kv : pending) refuse_acp_setting(rt, kv.second, message);
}

// v1's 45 s for a call (driver.py Rpc._call): a setting the harness never answers goes back, and the turn that
// never began ends, so no unconfirmed model is left shown past it.
Status DriverSessionManager::check_settings_deadline(Runtime& rt, std::uint64_t now_ms) {
    if (!acp_settings_wait(rt) || !rt.settings.since_ms || rt.closing_since_ms) return Status::ok();
    if (now_ms < *rt.settings.since_ms + kCodexBootStepTimeoutMs) return Status::ok();
    refuse_unanswered_acp_settings(rt, "no answer within 45 s");
    rt.refused_login = true;  // end_refused_driver: no turn opens on this driver any more (muse_host.cpp:185)
    return end_unbegun_acp_turn(
        rt, "The harness failed to start or returned an invalid or late RPC response (no answer to the session's "
            "model or effort setting within 45 s).",
        now_ms);
}

} // namespace nexus::app::drivers
