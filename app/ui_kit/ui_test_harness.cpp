#include "ui_test_harness.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace nexus::ui_kit {

namespace {

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char raw : s) {
        const unsigned char ch = static_cast<unsigned char>(raw);
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

std::string json_escape_str(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char ch : s) {
        if (ch == '"' || ch == '\\') {
            out.push_back('\\');
            out.push_back(ch);
        } else if (ch == '\n') {
            out.append("\\n");
        } else if (ch == '\r') {
            out.append("\\r");
        } else if (ch == '\t') {
            out.append("\\t");
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

} // namespace

UiTestHarness::UiTestHarness(
    std::string prelude_dir,
    nexus::starlark::CapabilitySet cap_policy,
    LockedUiPolicy ui_policy)
    : prelude_dir_(std::move(prelude_dir)),
      ui_policy_(std::move(ui_policy)),
      cap_host_(std::move(cap_policy), false),
      starlark_host_(cap_host_) {
    load_prelude();
}

void UiTestHarness::load_prelude() {
    prelude_modules_.clear();
    if (prelude_dir_.empty()) {
        return;
    }
    std::filesystem::path pdir(prelude_dir_);
    if (!std::filesystem::exists(pdir) || !std::filesystem::is_directory(pdir)) {
        return;
    }
    std::vector<std::filesystem::path> files;
    for (const auto& e : std::filesystem::directory_iterator(pdir)) {
        if (e.is_regular_file() && e.path().extension() == ".star") {
            files.push_back(e.path());
        }
    }
    std::sort(files.begin(), files.end());
    for (const auto& p : files) {
        std::ifstream ifs(p, std::ios::binary);
        if (ifs.is_open()) {
            std::string src((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            prelude_modules_.push_back(
                nexus::starlark::ModuleSource{p.filename().string(), std::move(src)});
        }
    }
}

std::set<std::string, std::less<>> UiTestHarness::compute_allowed_caps() const {
    const auto pol = cap_host_.policy();
    std::set<std::string, std::less<>> caps;
    if (pol.store_get) caps.emplace("store_get");
    if (pol.store_txn) caps.emplace("store_txn");
    if (pol.vault_secret_ref) caps.emplace("vault_secret_ref");
    if (pol.job_request) caps.emplace("job_request");
    if (pol.trace_emit) caps.emplace("trace_emit");
    if (pol.config_pin) caps.emplace("config_pin");
    return caps;
}

void UiTestHarness::emit_command_trace(std::string_view trace_action, std::string_view cmd_id) {
    if (trace_action.empty()) {
        return;
    }
    const auto pol = cap_host_.policy();
    if (!pol.trace_emit) {
        return;
    }
    std::string out;
    std::string payload = "{\"action\":\"";
    payload.append(json_escape_str(trace_action));
    payload.append("\",\"fields\":{\"command\":\"");
    payload.append(json_escape_str(cmd_id));
    payload.append("\"}}");
    (void)cap_host_.dispatch("trace_emit", payload, out);
}

bool UiTestHarness::reload_modules(
    const std::vector<nexus::starlark::ModuleSource>& user_modules,
    std::string_view ctx_json,
    std::string* out_error,
    std::optional<nexus::starlark::EvalLimits> limits) {
    std::vector<nexus::starlark::ModuleSource> combined;
    combined.reserve(prelude_modules_.size() + user_modules.size());
    for (const auto& p : prelude_modules_) {
        combined.push_back(p);
    }
    for (const auto& u : user_modules) {
        combined.push_back(u);
    }

    const nexus::starlark::ReloadResult res = starlark_host_.load_modules(combined, limits);
    if (!res.ok) {
        if (out_error != nullptr) {
            *out_error = res.error;
        }
        for (auto& [pid, ptr] : panels_) {
            (void)pid;
            ptr->record_compile_failure(res.error, "", 1u, 1u);
        }
        return false;
    }

    bool all_ok = true;
    for (auto& [pid, ptr] : panels_) {
        (void)pid;
        const PanelEvalOutcome ev = ptr->evaluate(
            starlark_host_,
            ctx_json,
            ui_policy_,
            static_cast<float>(viewport_height_),
            limits);
        if (!ev.ok) {
            all_ok = false;
            if (out_error != nullptr && out_error->empty()) {
                *out_error = ev.error;
            }
        }
    }
    return all_ok;
}

bool UiTestHarness::mount_panel(
    std::string panel_id,
    std::string module_name,
    std::string fn_name,
    std::string_view ctx_json,
    std::optional<nexus::starlark::EvalLimits> limits) {
    auto rt = std::make_unique<UiPanelRuntime>(panel_id, std::move(module_name), std::move(fn_name));
    rt->reserve_steady_state();
    const PanelEvalOutcome ev = rt->evaluate(
        starlark_host_,
        ctx_json,
        ui_policy_,
        static_cast<float>(viewport_height_),
        limits);
    panels_.emplace(std::move(panel_id), std::move(rt));
    return ev.ok;
}

bool UiTestHarness::evaluate_panel(
    std::string_view panel_id,
    std::string_view ctx_json,
    std::optional<nexus::starlark::EvalLimits> limits) {
    UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr) {
        return false;
    }
    return rt->evaluate(
        starlark_host_,
        ctx_json,
        ui_policy_,
        static_cast<float>(viewport_height_),
        limits).ok;
}

size_t UiTestHarness::mutate_store(
    std::string key,
    std::string json_value,
    std::string_view ctx_json) {
    cap_host_.set_store_value(key, std::move(json_value));
    size_t woken = 0;
    for (auto& [pid, rt] : panels_) {
        (void)pid;
        if (rt->should_wake_on_store_write(key)) {
            (void)rt->evaluate(
                starlark_host_,
                ctx_json,
                ui_policy_,
                static_cast<float>(viewport_height_));
            ++woken;
        }
    }
    return woken;
}

void UiTestHarness::set_viewport(uint32_t width, uint32_t height, std::string_view ctx_override_json) {
    viewport_width_ = width;
    viewport_height_ = height;
    std::string ctx = ctx_override_json.empty()
        ? ("{\"viewport\":{\"width\":" + std::to_string(width) + ",\"height\":" + std::to_string(height) + "}}")
        : std::string(ctx_override_json);
    for (auto& [pid, rt] : panels_) {
        (void)pid;
        (void)rt->evaluate(
            starlark_host_,
            ctx,
            ui_policy_,
            static_cast<float>(viewport_height_));
    }
}

CommandDispatchResult UiTestHarness::click(
    std::string_view panel_id,
    std::string_view key,
    bool confirmed) {
    CommandDispatchResult res{};
    UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr || !rt->has_last_good()) {
        res.error = "panel missing or has no live surface";
        return res;
    }
    const std::optional<uint32_t> nidx = rt->last_good().find_node_by_key(key);
    if (!nidx.has_value()) {
        res.error = "widget key not found";
        return res;
    }
    const UiNode& node = rt->last_good().nodes()[*nidx];
    if (node.has_flag(kNodeFlagDisabled)) {
        res.error = "widget is disabled";
        return res;
    }
    if (node.kind == WidgetKind::Toggle) {
        const KeyedWidgetState* existing = rt->local_state().find(key);
        const bool cur = (existing != nullptr && existing->has_checked)
            ? existing->checked
            : node.has_flag(kNodeFlagOpenOrChecked);
        rt->local_state().set_checked(key, !cur);
        rt->local_state().set_focused_key(key);
    } else if (node.kind == WidgetKind::Collapsible) {
        const KeyedWidgetState* existing = rt->local_state().find(key);
        const bool cur = (existing != nullptr && existing->has_expanded)
            ? existing->expanded
            : node.has_flag(kNodeFlagOpenOrChecked);
        rt->local_state().set_expanded(key, !cur);
        rt->local_state().set_focused_key(key);
    }

    if (node.action_idx == kInvalidIdx) {
        const_cast<UiReconciler&>(rt->reconciler())
            .reconcile(rt->last_good(), rt->local_state(), static_cast<float>(viewport_height_));
        res.ok = true;
        return res;
    }
    const UiAction& act = rt->last_good().actions()[node.action_idx];
    res = rt->dispatch_action(starlark_host_, act, ui_policy_, compute_allowed_caps(), confirmed);
    if (res.ok && act.kind == IntentKind::Command) {
        emit_command_trace(res.trace_action, rt->last_good().str(act.target_str));
    }
    return res;
}

CommandDispatchResult UiTestHarness::trigger_shortcut(
    std::string_view panel_id,
    std::string_view shortcut,
    std::string_view args_json,
    bool confirmed) {
    CommandDispatchResult res{};
    UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr || !rt->has_last_good()) {
        res.error = "panel missing or has no live surface";
        return res;
    }
    const UiCommand* cmd = rt->last_good().find_command_by_shortcut(shortcut);
    if (cmd == nullptr) {
        res.error = "no command bound to shortcut";
        return res;
    }
    return dispatch_command(panel_id, rt->last_good().str(cmd->id_str), args_json, confirmed);
}

CommandDispatchResult UiTestHarness::dispatch_command(
    std::string_view panel_id,
    std::string_view command_id,
    std::string_view args_json,
    bool confirmed) {
    CommandDispatchResult res{};
    UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr) {
        res.error = "panel not mounted";
        return res;
    }
    res = rt->dispatch_command(
        starlark_host_,
        command_id,
        args_json,
        ui_policy_,
        compute_allowed_caps(),
        confirmed);
    if (res.ok) {
        emit_command_trace(res.trace_action, command_id);
    }
    return res;
}

void UiTestHarness::set_input(
    std::string_view panel_id,
    std::string_view key,
    std::string_view text,
    uint32_t caret,
    uint32_t sel_start,
    uint32_t sel_end) {
    UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr) return;
    rt->local_state().set_draft(key, text, caret, sel_start, sel_end);
    rt->local_state().set_focused_key(key);
    const_cast<UiReconciler&>(rt->reconciler())
        .reconcile(rt->last_good(), rt->local_state(), static_cast<float>(viewport_height_));
}

void UiTestHarness::set_scroll(std::string_view panel_id, std::string_view key, float y) {
    UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr) return;
    rt->local_state().set_scroll(key, y);
    const_cast<UiReconciler&>(rt->reconciler())
        .reconcile(rt->last_good(), rt->local_state(), static_cast<float>(viewport_height_));
}

void UiTestHarness::set_split(std::string_view panel_id, std::string_view key, float ratio) {
    UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr) return;
    rt->local_state().set_split_ratio(key, ratio);
    const_cast<UiReconciler&>(rt->reconciler())
        .reconcile(rt->last_good(), rt->local_state(), static_cast<float>(viewport_height_));
}

void UiTestHarness::set_sort(std::string_view panel_id, std::string_view key, std::string_view col, bool desc) {
    UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr) return;
    rt->local_state().set_sort(key, col, desc);
    const_cast<UiReconciler&>(rt->reconciler())
        .reconcile(rt->last_good(), rt->local_state(), static_cast<float>(viewport_height_));
}

void UiTestHarness::set_filter(std::string_view panel_id, std::string_view key, std::string_view text) {
    UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr) return;
    rt->local_state().set_filter(key, text);
    const_cast<UiReconciler&>(rt->reconciler())
        .reconcile(rt->last_good(), rt->local_state(), static_cast<float>(viewport_height_));
}

void UiTestHarness::select_tab(std::string_view panel_id, std::string_view key, std::string_view tab_key) {
    UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr) return;
    rt->local_state().set_active_tab(key, tab_key);
    const_cast<UiReconciler&>(rt->reconciler())
        .reconcile(rt->last_good(), rt->local_state(), static_cast<float>(viewport_height_));
}

std::optional<FixScriptRequest> UiTestHarness::click_diagnostic_fix(std::string_view panel_id) {
    const UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr || !rt->banner().active) {
        return std::nullopt;
    }
    FixScriptRequest req{};
    req.panel_id = rt->banner().panel_id;
    req.module = rt->banner().module;
    req.line = rt->banner().line;
    req.col = rt->banner().col;
    req.error = rt->banner().message;
    fix_requests_.push_back(req);
    emit_command_trace("diagnostic_fix_clicked", rt->banner().fix_action_target);
    return req;
}

std::vector<uint8_t> UiTestHarness::export_handover(std::string_view panel_id) const {
    const UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr) {
        return {};
    }
    return rt->local_state().save_handover();
}

bool UiTestHarness::import_handover(
    std::string_view panel_id,
    const std::vector<uint8_t>& blob,
    std::string& out_error) {
    UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr) {
        out_error = "panel not mounted";
        return false;
    }
    if (!rt->local_state().restore_handover(blob, out_error)) {
        return false;
    }
    if (rt->has_last_good()) {
        const_cast<UiReconciler&>(rt->reconciler())
            .reconcile(rt->last_good(), rt->local_state(), static_cast<float>(viewport_height_));
    }
    return true;
}

std::vector<PaletteCommandInfo> UiTestHarness::search_palette(
    std::string_view panel_id,
    std::string_view query) const {
    std::vector<PaletteCommandInfo> out;
    const UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr || !rt->has_last_good()) {
        return out;
    }
    const std::string q_low = to_lower_ascii(query);
    for (const UiCommand& c : rt->last_good().commands()) {
        if (!c.palette) continue;
        const std::string_view id = rt->last_good().str(c.id_str);
        const std::string_view title = rt->last_good().str(c.title_str);
        const std::string id_low = to_lower_ascii(id);
        const std::string title_low = to_lower_ascii(title);
        if (q_low.empty() ||
            id_low.find(q_low) != std::string::npos ||
            title_low.find(q_low) != std::string::npos) {
            out.push_back(PaletteCommandInfo{
                std::string(id),
                std::string(title),
                std::string(rt->last_good().str(c.shortcut_str)),
                std::string(rt->last_good().str(c.capability_str)),
                !rt->last_good().str(c.confirm_str).empty(),
            });
        }
    }
    return out;
}

const ReconciledNode* UiTestHarness::find_by_key(
    std::string_view panel_id,
    std::string_view key) const noexcept {
    const UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr) return nullptr;
    return rt->reconciler().find_by_key(key);
}

std::vector<const ReconciledNode*> UiTestHarness::find_all_by_kind(
    std::string_view panel_id,
    WidgetKind kind) const {
    std::vector<const ReconciledNode*> out;
    const UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr) return out;
    for (const ReconciledNode& n : rt->reconciler().nodes()) {
        if (n.kind == kind) {
            out.push_back(&n);
        }
    }
    return out;
}

std::vector<const ReconciledNode*> UiTestHarness::find_by_text_contains(
    std::string_view panel_id,
    std::string_view substr) const {
    std::vector<const ReconciledNode*> out;
    const UiPanelRuntime* rt = panel(panel_id);
    if (rt == nullptr) return out;
    for (const ReconciledNode& n : rt->reconciler().nodes()) {
        if ((!n.label.empty() && n.label.find(substr) != std::string_view::npos) ||
            (!n.value.empty() && n.value.find(substr) != std::string_view::npos)) {
            out.push_back(&n);
        }
    }
    return out;
}

UiPanelRuntime* UiTestHarness::panel(std::string_view panel_id) noexcept {
    auto it = panels_.find(panel_id);
    if (it == panels_.end()) return nullptr;
    return it->second.get();
}

const UiPanelRuntime* UiTestHarness::panel(std::string_view panel_id) const noexcept {
    auto it = panels_.find(panel_id);
    if (it == panels_.end()) return nullptr;
    return it->second.get();
}

} // namespace nexus::ui_kit
