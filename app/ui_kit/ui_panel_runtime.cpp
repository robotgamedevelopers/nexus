#include "ui_reconciler.h"

#include <algorithm>

namespace nexus::ui_kit {

namespace {
bool extract_err_location(std::string_view text, std::string& mod, uint32_t& line, uint32_t& col) {
    // Expect pattern `module:line:col: message` from A13 errors.
    const size_t first = text.find(':');
    if (first == std::string_view::npos || first == 0) {
        return false;
    }
    const size_t second = text.find(':', first + 1);
    if (second == std::string_view::npos) {
        return false;
    }
    const size_t third = text.find(':', second + 1);
    if (third == std::string_view::npos) {
        return false;
    }
    auto parse_u32 = [](std::string_view s, uint32_t& out) -> bool {
        if (s.empty()) return false;
        uint32_t v = 0;
        for (char ch : s) {
            if (ch < '0' || ch > '9') return false;
            v = v * 10u + static_cast<uint32_t>(ch - '0');
        }
        out = v;
        return true;
    };
    uint32_t l = 0;
    uint32_t c = 0;
    if (!parse_u32(text.substr(first + 1, second - first - 1), l) ||
        !parse_u32(text.substr(second + 1, third - second - 1), c)) {
        return false;
    }
    mod.assign(text.data(), first);
    line = l;
    col = c;
    return true;
}

} // namespace

void UiPanelRuntime::ensure_error_fallback_rendered(float viewport_height_px) {
    if (has_last_good_) return;
    std::string detail = "View error (" + banner_.module + ":" + std::to_string(banner_.line) + ":" +
                         std::to_string(banner_.col) + "): " + banner_.message;
    last_good_.build_error_fallback(panel_id_, "View Error", detail);
    reconciler_.reconcile(last_good_, local_state_, viewport_height_px);
}

void UiPanelRuntime::reserve_steady_state(
    size_t bytes_cap,
    size_t node_cap,
    size_t prop_cap,
    size_t child_cap,
    size_t string_cap,
    size_t utf8_cap) {
    staging_bytes_.reserve(bytes_cap);
    ctx_scratch_.reserve(1024u);
    err_scratch_.reserve(512u);
    last_good_.reserve_for_steady_state(node_cap, prop_cap, child_cap, string_cap, utf8_cap);
    staging_arena_.reserve_for_steady_state(node_cap, prop_cap, child_cap, string_cap, utf8_cap);
    reconciler_.reserve(node_cap);
}

PanelEvalOutcome UiPanelRuntime::evaluate(
    const nexus::starlark::StarlarkHost& host,
    std::string_view ctx_json,
    const LockedUiPolicy& policy,
    float viewport_height_px,
    std::optional<nexus::starlark::EvalLimits> limits) {
    ++eval_count_;
    ctx_scratch_.assign(ctx_json.data(), ctx_json.size());
    staging_bytes_.clear();

    const nexus::starlark::UiEvalResult res =
        host.eval_ui(module_name_, fn_name_, ctx_scratch_, staging_bytes_, limits);

    PanelEvalOutcome out{};
    out.starlark_steps = res.stats.steps;
    out.duration_us = res.stats.duration_us;

    if (!res.ok) {
        banner_.active = true;
        banner_.last_good_preserved = has_last_good_;
        banner_.panel_id = panel_id_;
        banner_.module = res.err_module.empty() ? module_name_ : res.err_module;
        banner_.line = res.err_line;
        banner_.col = res.err_col;
        banner_.message = res.error;
        ensure_error_fallback_rendered(viewport_height_px);
        out.ok = false;
        out.used_last_good = has_last_good_;
        out.live_revision = live_revision_;
        out.error = res.error;
        return out;
    }

    if (!ingest_encoded_arena(staging_bytes_.data(), staging_bytes_.size(), policy, err_scratch_, viewport_height_px)) {
        banner_.active = true;
        banner_.last_good_preserved = has_last_good_;
        banner_.panel_id = panel_id_;
        banner_.module = module_name_;
        banner_.line = 1u;
        banner_.col = 1u;
        banner_.message = err_scratch_;
        ensure_error_fallback_rendered(viewport_height_px);
        out.ok = false;
        out.used_last_good = has_last_good_;
        out.live_revision = live_revision_;
        out.error = err_scratch_;
        return out;
    }

    out.ok = true;
    out.used_last_good = false;
    out.live_revision = live_revision_;
    return out;
}

bool UiPanelRuntime::ingest_encoded_arena(
    const uint8_t* data,
    size_t len,
    const LockedUiPolicy& policy,
    std::string& out_error,
    float viewport_height_px) {
    if (!staging_arena_.decode_from(data, len, out_error)) {
        return false;
    }
    if (!staging_arena_.validate_policy(policy, out_error)) {
        return false;
    }
    std::swap(last_good_, staging_arena_);
    has_last_good_ = true;
    ++live_revision_;
    banner_.active = false;
    banner_.last_good_preserved = false;
    banner_.message.clear();
    reconciler_.reconcile(last_good_, local_state_, viewport_height_px);
    return true;
}

void UiPanelRuntime::record_compile_failure(
    std::string_view error,
    std::string_view module,
    uint32_t line,
    uint32_t col) {
    banner_.active = true;
    banner_.last_good_preserved = has_last_good_;
    banner_.panel_id = panel_id_;
    banner_.message.assign(error.data(), error.size());
    if (!module.empty()) {
        banner_.module.assign(module.data(), module.size());
        banner_.line = line;
        banner_.col = col;
    } else if (!extract_err_location(error, banner_.module, banner_.line, banner_.col)) {
        banner_.module = module_name_;
        banner_.line = 1u;
        banner_.col = 1u;
    }
    ensure_error_fallback_rendered();
}

bool UiPanelRuntime::should_wake_on_store_write(std::string_view mutated_key) const noexcept {
    if (!has_last_good_) {
        return true;
    }
    if (banner_.active) {
        return false;
    }
    return last_good_.watches_match(mutated_key);
}

CommandDispatchResult UiPanelRuntime::dispatch_action(
    const nexus::starlark::StarlarkHost& host,
    const UiAction& action,
    const LockedUiPolicy& policy,
    const std::set<std::string, std::less<>>& allowed_capabilities,
    bool confirmed) {
    CommandDispatchResult out{};
    const std::string_view target = last_good_.str(action.target_str);
    const std::string_view payload = last_good_.str(action.payload_str);

    if (action.has_confirm && !confirmed) {
        out.ok = false;
        out.needs_confirmation = true;
        out.error = "action requires confirmation";
        return out;
    }

    out.ok = false;
    out.error = "unknown action intent kind";
    switch (action.kind) {
        case IntentKind::SetLocal: {
            if (target.empty()) {
                out.ok = false;
                out.error = "empty set_local state key";
            } else {
                local_state_.set_custom_json(target, payload.empty() ? "null" : payload);
                reconciler_.reconcile(last_good_, local_state_);
                out.ok = true;
                out.error.clear();
            }
            break;
        }
        case IntentKind::Command: {
            out = dispatch_command(
                host,
                target,
                payload.empty() ? "{}" : payload,
                policy,
                allowed_capabilities,
                confirmed);
            break;
        }
    }
    return out;
}

CommandDispatchResult UiPanelRuntime::dispatch_command(
    const nexus::starlark::StarlarkHost& host,
    std::string_view command_id,
    std::string_view args_json,
    const LockedUiPolicy& policy,
    const std::set<std::string, std::less<>>& allowed_capabilities,
    bool confirmed) {
    CommandDispatchResult out{};
    if (policy.is_command_reserved(command_id)) {
        out.ok = false;
        out.capability_denied = true;
        out.error = "cannot dispatch reserved internal command";
        return out;
    }
    if (!has_last_good_) {
        out.ok = false;
        out.error = "panel has no live surface";
        return out;
    }
    const UiCommand* cmd = last_good_.find_command(command_id);
    if (cmd == nullptr) {
        out.ok = false;
        out.error = "unknown panel command";
        return out;
    }
    const std::string_view shortcut = last_good_.str(cmd->shortcut_str);
    if (policy.is_chord_locked(shortcut)) {
        out.ok = false;
        out.capability_denied = true;
        out.error = "command bound to locked rescue/client chord";
        return out;
    }
    const std::string_view cap = last_good_.str(cmd->capability_str);
    if (!cap.empty() && allowed_capabilities.find(cap) == allowed_capabilities.end()) {
        out.ok = false;
        out.capability_denied = true;
        out.error = "command capability denied by S2 policy";
        return out;
    }
    const std::string_view confirm = last_good_.str(cmd->confirm_str);
    if (!confirm.empty() && !confirmed) {
        out.ok = false;
        out.needs_confirmation = true;
        out.error = "command requires confirmation";
        return out;
    }

    const std::string_view handler = last_good_.str(cmd->handler_str);
    const std::string_view trace_action = last_good_.str(cmd->trace_action_str);
    out.trace_action.assign(trace_action.data(), trace_action.size());

    std::string wrapped_args = "[";
    wrapped_args.append(args_json.empty() ? "{}" : args_json);
    wrapped_args.push_back(']');

    const nexus::starlark::CallResult call_res =
        host.call(module_name_, std::string(handler), wrapped_args);
    out.ok = call_res.ok;
    out.handler_result_json = call_res.result_json;
    out.error = call_res.error;
    return out;
}

} // namespace nexus::ui_kit
