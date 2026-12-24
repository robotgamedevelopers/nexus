// The person's acts on a session (app/sync/session_action.h): the window's half, which sends them, and the server's,
// which carries out each after its commit, in its place among the person's prompts (dispatch_window_prompts). As
// v1.0.80 src/sync/hub.cpp Hub::apply, takeQueueAction and set. A stop is not here: it is the /stop path itself.
//
// What an act does is asked of the game: when an empty Enter takes the queue (scripts/views/session_actions.star), how
// the queued prompts are joined (scripts/policy/take_queue.star), and what a setting may be, with the words of a refusal
// (scripts/policy/session_settings.star). A script that fails does nothing to the session, and the log says so.
#include "app/engine/engine.h"
#include "app/starlark/json_lite.h"
#include "app/sync/picker_info.h"
#include "app/sync/session_action.h"
#include "app/sync/sync_facts.h"

#include <algorithm>
#include <cstdio>
#include <optional>

namespace nexus::app::engine {
namespace {

namespace jl = nexus::starlark::detail;

// The function's answer: nullopt when it failed (said in the log), else its value.
std::optional<jl::JsonValue> ask_game(starlark::StarlarkHost* host, const char* module, const char* fn,
                                      const std::string& args) {
    if (!host) return std::nullopt;
    const auto called = host->call(module, fn, args);
    jl::JsonValue value;
    std::string why;
    if (called.ok && jl::parse_json(called.result_json, value, why)) return value;
    std::fprintf(stderr, "nexus engine: %s %s failed: %s\n", module, fn,
                 called.ok ? why.c_str() : called.error.c_str());
    return std::nullopt;
}

} // namespace

drivers::Status UnifiedServerEngine::carry_out_session_action(const sync::PromptOutboxRecord& row,
                                                              std::uint64_t now_ms) {
    const auto& sid = row.session_id;
    const auto* snap = drivers_->session(sid);
    if (!snap) return drivers::Status::not_found("unknown session: " + sid);

    if (row.action == sync::kCmdSessionTakeQueue) {
        const auto queued = std::count_if(snap->queue.begin(), snap->queue.end(),
                                          [](const auto& p) { return !p.is_peer && !p.is_wake; });
        const auto plan = ask_game(starlark_.get(), "scripts/policy/take_queue.star", "take_queue",
                                   std::string("[{\"turn_open\":") + (snap->open_turn != 0 ? "true" : "false") +
                                       ",\"queued\":" + std::to_string(queued) + "}]");
        // The person's empty Enter is their prompt to the AI: it ends the AI's stop, whatever the script said. The
        // caller ends it for the AI's other sessions and its mail, as for a prompt.
        if (const auto ended = drivers_->end_stop_by_person(sid, now_ms); !ended.is_ok()) return ended;
        const auto* fields = plan ? plan->as_object() : nullptr;
        if (!fields) return drivers::Status::ok();      // idle, or working with nothing queued: nothing to take
        const auto join = fields->find("join");
        if (join == fields->end() || !join->second.as_string()) {
            std::fprintf(stderr, "nexus engine: take_queue gave no join text; nothing is taken\n");
            return drivers::Status::ok();
        }
        return drivers_->take_queue(sid, *join->second.as_string(), now_ms);
    }

    const bool model = row.action == sync::kCmdSessionSetModel;
    if (!model && row.action != sync::kCmdSessionSetEffort)
        return drivers::Status::refused("unknown act on a session: " + row.action);
    if (const auto words = setting_refusal(sid, model, row.prompt)) return drivers_->append_mid_turn_notice(sid, *words);
    return drivers_->set_model_or_effort(sid, model, row.prompt);
}

std::optional<drivers::Status> UnifiedServerEngine::typed_setting(const std::string& sid, const std::string& op,
                                                                  const std::vector<std::string>& args) {
    const auto* snap = drivers_->session(sid);
    if (!snap) return std::nullopt;
    const std::string harness(drivers::harness_name(snap->config.harness));
    const auto record = store_->get(sync::kKindModelCatalog, sync::model_catalog_key(harness, snap->config.account));
    const auto catalog = record ? sync::record_facts_json(sync::kKindModelCatalog, *record) : std::nullopt;
    if (!catalog) return std::nullopt;
    std::string words;
    for (const auto& arg : args) words += (words.empty() ? "" : ",") + jl::json_escape(arg);
    const auto answer = ask_game(starlark_.get(), "scripts/policy/setting_commands.star", "setting_command",
                                 "[" + jl::json_escape(op) + ",[" + words + "]," + jl::json_escape(harness) + "," +
                                     jl::json_escape(snap->config.model) + "," + jl::json_escape(snap->config.effort) +
                                     "," + *catalog + "]");
    const auto* fields = answer ? answer->as_object() : nullptr;
    if (!fields) return std::nullopt;
    const auto text = [&](const char* name) -> const std::string* {
        const auto it = fields->find(name);
        return it == fields->end() ? nullptr : it->second.as_string();
    };
    if (const auto* notice = text("notice")) return drivers_->append_mid_turn_notice(sid, *notice);
    for (const bool model : {true, false}) {
        const auto* value = text(model ? "model" : "effort");
        if (value == nullptr) continue;
        if (const auto set = drivers_->set_model_or_effort(sid, model, *value); !set.is_ok()) return set;
    }
    return drivers::Status::ok();
}

std::optional<std::string> UnifiedServerEngine::setting_refusal(const std::string& sid, bool model,
                                                                const std::string& text) {
    const auto* snap = drivers_->session(sid);
    const auto answer = ask_game(starlark_.get(), "scripts/policy/session_settings.star", "setting_refused",
                                 std::string("[\"") + (model ? "model" : "effort") + "\"," + jl::json_escape(text) +
                                     ",\"" + std::string(snap ? drivers::harness_name(snap->config.harness) : "") + "\"]");
    // A script that fails (said in the log) refuses nothing: the harness still judges what it is told.
    if (!answer || !answer->as_string()) return std::nullopt;
    return *answer->as_string();
}

store::Status UnifiedServerEngine::record_action_result(const sync::PromptOutboxRecord& row,
                                                        const sync::PromptDispatchOutcome& result) {
    // A stop or a take that failed is shown on the session, as a typed /stop's failure is.
    if (row.action == sync::kCmdSessionStop || row.action == sync::kCmdSessionTakeQueue)
        return record_prompt_result(row, &result);
    if (!result.ok) {
        std::fprintf(stderr, "nexus engine: %s of session %s was not done\n", row.action.c_str(),
                     row.session_id.c_str());
    }
    // Shown in this tick, as a prompt's result is (record_prompt_result).
    const auto* snap = drivers_->session(row.session_id);
    std::uint64_t id = 0;
    if (!snap || !window_session_allowed(row.session_id, window_prompt_routes()) ||
        !sync::parse_canonical_session_id(row.session_id, id)) return store::Status::ok();
    return project_driver(*snap, id);
}

sync::Status UnifiedWindowEngine::send_session_action(const char* command, std::uint64_t session_id,
                                                      const std::string& text) {
    if (!open_ || !win_sync_ || awaiting_window_handover_)
        return sync::Status::make(sync::Code::Closed, "window disconnected");
    if (checkpoint_blocked_)
        return sync::Status::make(sync::Code::Refused, "composer checkpoint could not be read");
    std::uint64_t seq = 0;
    const auto sent = win_sync_->send_command(
        command, sync::encode_session_action_payload({std::to_string(session_id), text}), &seq);
    if (sent.is_ok()) session_action_commands_.emplace(seq, SentAction{session_id, command});
    return sent;
}

void UnifiedWindowEngine::apply_session_action_results() {
    if (!win_sync_) return;
    for (auto it = session_action_commands_.begin(); it != session_action_commands_.end();) {
        const auto result = win_sync_->take_command_result(it->first);
        if (!result) {
            ++it;
            continue;
        }
        if (!result->accepted) {
            const std::string why(result->payload.begin(), result->payload.end());
            std::fprintf(stderr, "nexus window: the server declined %s: %s\n", it->second.command.c_str(), why.c_str());
            // A stop that was not done is always said (handle_session_switch_key says one that could not be sent).
            if (it->second.command == sync::kCmdSessionStop)
                shell_.append_session_command_notice(it->second.session_id, "Could not stop: " + why);
        }
        it = session_action_commands_.erase(it);
    }
}

bool UnifiedWindowEngine::take_queue_on_empty_enter(bool command_key) {
    const auto* tab = shell_.tab_strip().active_tab();
    if (!shell_.client_lock().draws_content() || !tab || tab->group != window::TabGroup::Ai || tab->session_id == 0 ||
        !win_sync_) return false;
    const auto sid = tab->session_id;
    auto& draft = shell_.draft_for_session(sid);
    if (draft.text.find_first_not_of(" \t\n\r\f\v") != std::string::npos || !draft.quoted_images.empty() ||
        !draft.quoted_text_blocks.empty() || draft_upload_pending(sid)) return false;

    std::size_t queued = 0;
    std::vector<std::string> prompts;
    if (const auto held = win_sync_->get(sync::kKindSessionPromptQueue, std::to_string(sid));
        held && sync::decode_session_prompt_queue(held->value, prompts)) queued = prompts.size();
    // A full send counts a prompt still on the link too (v1 src/view.cpp promptKey).
    if (command_key && draft_submissions_.count(sid) != 0) ++queued;
    const bool busy = shell_.cursor_for_session(sid).state().look == sync::CursorLook::Pulse;
    const auto act = ask_game(starlark_.get(), "scripts/views/session_actions.star", "empty_enter",
                              std::string("[\"") + (command_key ? "Command+Enter" : "Enter") + "\"," +
                                  (busy ? "true," : "false,") + std::to_string(queued) + "]");
    if (!act || !act->as_string() || *act->as_string() != "take_queue") return false;
    const auto sent = send_session_action(sync::kCmdSessionTakeQueue, sid);
    if (!sent.is_ok()) {
        std::fprintf(stderr, "nexus window: could not take the queue: %s\n", sent.message.c_str());
        return true;
    }
    draft = window::DraftState{};
    return true;
}

} // namespace nexus::app::engine
