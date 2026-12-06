#pragma once

#include "ui_reconciler.h"

#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::ui_kit {

struct PaletteCommandInfo {
    std::string id;
    std::string title;
    std::string shortcut;
    std::string capability;
    bool requires_confirm = false;
};

struct FixScriptRequest {
    std::string panel_id;
    std::string module;
    uint32_t line = 0;
    uint32_t col = 0;
    std::string error;
};

class UiTestHarness {
public:
    explicit UiTestHarness(
        std::string prelude_dir,
        nexus::starlark::CapabilitySet cap_policy = nexus::starlark::CapabilitySet{},
        LockedUiPolicy ui_policy = LockedUiPolicy{});

    [[nodiscard]] bool reload_modules(
        const std::vector<nexus::starlark::ModuleSource>& user_modules,
        std::string_view ctx_json = "{}",
        std::string* out_error = nullptr,
        std::optional<nexus::starlark::EvalLimits> limits = std::nullopt);

    [[nodiscard]] bool mount_panel(
        std::string panel_id,
        std::string module_name,
        std::string fn_name,
        std::string_view ctx_json = "{}",
        std::optional<nexus::starlark::EvalLimits> limits = std::nullopt);

    [[nodiscard]] bool evaluate_panel(
        std::string_view panel_id,
        std::string_view ctx_json = "{}",
        std::optional<nexus::starlark::EvalLimits> limits = std::nullopt);

    // Mutates A2/CapabilityHost Store and re-evaluates ONLY panels whose watches match `key`.
    size_t mutate_store(
        std::string key,
        std::string json_value,
        std::string_view ctx_json = "{}");

    void set_viewport(uint32_t width, uint32_t height, std::string_view ctx_override_json = "");

    // Headless interactions.
    [[nodiscard]] CommandDispatchResult click(
        std::string_view panel_id,
        std::string_view key,
        bool confirmed = false);

    [[nodiscard]] CommandDispatchResult trigger_shortcut(
        std::string_view panel_id,
        std::string_view shortcut,
        std::string_view args_json = "{}",
        bool confirmed = false);

    [[nodiscard]] CommandDispatchResult dispatch_command(
        std::string_view panel_id,
        std::string_view command_id,
        std::string_view args_json = "{}",
        bool confirmed = false);

    void set_input(
        std::string_view panel_id,
        std::string_view key,
        std::string_view text,
        uint32_t caret,
        uint32_t sel_start = 0,
        uint32_t sel_end = 0);
    void set_scroll(std::string_view panel_id, std::string_view key, float y);
    void set_split(std::string_view panel_id, std::string_view key, float ratio);
    void set_sort(std::string_view panel_id, std::string_view key, std::string_view col, bool desc);
    void set_filter(std::string_view panel_id, std::string_view key, std::string_view text);
    void select_tab(std::string_view panel_id, std::string_view key, std::string_view tab_key);

    [[nodiscard]] std::optional<FixScriptRequest> click_diagnostic_fix(std::string_view panel_id);

    // L6 Swap Handover helpers.
    [[nodiscard]] std::vector<uint8_t> export_handover(std::string_view panel_id) const;
    [[nodiscard]] bool import_handover(
        std::string_view panel_id,
        const std::vector<uint8_t>& blob,
        std::string& out_error);

    // Query helpers.
    [[nodiscard]] std::vector<PaletteCommandInfo> search_palette(
        std::string_view panel_id,
        std::string_view query) const;

    [[nodiscard]] const ReconciledNode* find_by_key(
        std::string_view panel_id,
        std::string_view key) const noexcept;

    [[nodiscard]] std::vector<const ReconciledNode*> find_all_by_kind(
        std::string_view panel_id,
        WidgetKind kind) const;

    [[nodiscard]] std::vector<const ReconciledNode*> find_by_text_contains(
        std::string_view panel_id,
        std::string_view substr) const;

    [[nodiscard]] UiPanelRuntime* panel(std::string_view panel_id) noexcept;
    [[nodiscard]] const UiPanelRuntime* panel(std::string_view panel_id) const noexcept;

    [[nodiscard]] nexus::starlark::CapabilityHost& capabilities() noexcept { return cap_host_; }
    [[nodiscard]] const nexus::starlark::CapabilityHost& capabilities() const noexcept { return cap_host_; }
    [[nodiscard]] nexus::starlark::StarlarkHost& starlark_host() noexcept { return starlark_host_; }
    [[nodiscard]] const LockedUiPolicy& ui_policy() const noexcept { return ui_policy_; }
    [[nodiscard]] const std::vector<FixScriptRequest>& fix_requests() const noexcept { return fix_requests_; }

private:
    void load_prelude();
    [[nodiscard]] std::set<std::string, std::less<>> compute_allowed_caps() const;
    void emit_command_trace(std::string_view trace_action, std::string_view cmd_id);

    std::string prelude_dir_;
    LockedUiPolicy ui_policy_;
    nexus::starlark::CapabilityHost cap_host_;
    nexus::starlark::StarlarkHost starlark_host_;
    std::vector<nexus::starlark::ModuleSource> prelude_modules_;
    std::map<std::string, std::unique_ptr<UiPanelRuntime>, std::less<>> panels_;
    uint32_t viewport_width_ = 1280u;
    uint32_t viewport_height_ = 720u;
    std::vector<FixScriptRequest> fix_requests_;
};

} // namespace nexus::ui_kit
