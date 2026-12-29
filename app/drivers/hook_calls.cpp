#include "hook_calls.h"

#include "harness_update.h"

namespace nexus::app::drivers {

JsonValue claude_guard_hooks(GuardHooks which) {
    // The Agent SDK's initialize request (v1.0.80's @anthropic-ai/claude-agent-sdk): {event: [{matcher,
    // hookCallbackIds, timeout}]}, matcher and timeout left out as v1 left them.
    JsonValue::Object matcher;
    if (which == GuardHooks::LaterWork) {
        std::string tools;
        for (const std::string_view tool : kLaterWorkTools) tools += (tools.empty() ? "" : "|") + std::string(tool);
        matcher["matcher"] = tools;
    }
    matcher["hookCallbackIds"] = JsonValue(JsonValue::Array{JsonValue(std::string(kGuardHookCallbackId))});
    // Fail closed: with no answer (nexus stalled, the line lost, the driver handed over) the call is refused, never
    // run.
    matcher["onFailure"] = "block";
    matcher["timeout"] = static_cast<std::int64_t>(kGuardHookTimeoutSeconds);
    JsonValue::Object hooks;
    hooks["PreToolUse"] = JsonValue(JsonValue::Array{JsonValue(std::move(matcher))});
    return JsonValue(std::move(hooks));
}

bool claude_holds_guard_hooks(std::string_view version) {
    std::uint64_t maj = 0;
    std::uint64_t min = 0;
    std::uint64_t pat = 0;
    if (!parse_semver(version, maj, min, pat)) return false;
    return compare_semver(version, kGuardHookMinClaudeVersion) >= 0;
}

bool take_claude_hook_callback(const JsonValue& doc, HookCall& out) {
    if (doc.get_str("type") != "control_request") return false;
    const JsonValue* req = doc.get("request");
    if (req == nullptr || !req->is_object() || req->get_str("subtype") != "hook_callback") return false;
    HookCall call;
    call.foreign = req->get_str("callback_id") != kGuardHookCallbackId;
    call.request_id = doc.get_str("request_id").value_or("");
    if (const JsonValue* input = req->get("input"); input != nullptr && input->is_object()) {
        call.tool_name = input->get_str("tool_name").value_or("");
        call.cwd = input->get_str("cwd").value_or("");
        if (const JsonValue* tool_input = input->get("tool_input"); tool_input != nullptr && tool_input->is_object()) {
            call.command = tool_input->get_str("command");
            call.durable = tool_input->get_bool("durable").value_or(false);
            for (const char* field : kHookPathFields) {
                if (auto text = tool_input->get_str(field)) call.paths.emplace_back(field, std::move(*text));
            }
        }
    }
    out = std::move(call);
    return true;
}

std::string claude_hook_answer_line(std::string_view request_id, const std::optional<std::string>& deny_reason) {
    JsonValue::Object answer;
    if (deny_reason) {
        JsonValue::Object specific;
        specific["hookEventName"] = "PreToolUse";
        specific["permissionDecision"] = "deny";
        specific["permissionDecisionReason"] = *deny_reason;
        answer["hookSpecificOutput"] = JsonValue(std::move(specific));
    }
    JsonValue::Object response;
    response["subtype"] = "success";
    response["request_id"] = std::string(request_id);
    response["response"] = JsonValue(std::move(answer));
    JsonValue::Object root;
    root["type"] = "control_response";
    root["response"] = JsonValue(std::move(response));
    return JsonValue(std::move(root)).dump();
}

void HookCallLedger::begin_launch(std::uint64_t launch) {
    launch_ = launch;
    running_ = true;
    if (!faults_.keep_old_calls) pending_.clear();
    answered_.clear();
}

void HookCallLedger::end_launch() {
    running_ = false;
    pending_.clear();
    answered_.clear();
}

bool HookCallLedger::receive(const std::string& request_id) {
    if (!running_ || pending_.count(request_id) != 0 || answered_.count(request_id) != 0) return false;
    pending_.insert(request_id);
    return true;
}

bool HookCallLedger::answer(std::uint64_t launch, const std::string& request_id) {
    if (!running_ || (launch != launch_ && !faults_.answer_any_launch) || pending_.count(request_id) == 0) return false;
    if (!faults_.answer_twice) pending_.erase(request_id);
    answered_.insert(request_id);
    return true;
}

} // namespace nexus::app::drivers
