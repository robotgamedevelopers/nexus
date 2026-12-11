#pragma once

#include "starlark.h"
#include "ui_arena.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::ui_kit {

struct KeyedWidgetState {
    float scroll_offset_y = 0.0f;
    float split_ratio = -1.0f; // < 0 means use node metric_a
    bool has_draft = false;
    std::string draft_text;
    uint32_t caret_pos = 0;
    uint32_t sel_start = 0;
    uint32_t sel_end = 0;
    bool has_sort = false;
    std::string sort_column;
    bool sort_descending = false;
    std::string filter_text;
    std::string selected_key;
    std::string active_tab_key;
    bool has_expanded = false;
    bool expanded = false;
    bool has_checked = false;
    bool checked = false;
    std::string custom_json;
};

struct ReconciledNode {
    uint32_t node_idx = kInvalidIdx;
    WidgetKind kind = WidgetKind::Column;
    Tone tone = Tone::Default;
    uint16_t flags = 0;
    std::string_view key;
    std::string_view label;
    std::string_view value;
    float scroll_offset_y = 0.0f;
    float split_ratio = 0.5f;
    bool open_or_checked = false;
    uint32_t visible_row_start = 0;
    uint32_t visible_row_end = 0;
    uint32_t caret_pos = 0;
    uint32_t sel_start = 0;
    uint32_t sel_end = 0;
    std::string_view filter_text;
    std::string_view active_tab_key;
    std::string_view selected_key;
    std::string_view sort_column;
    bool sort_descending = false;
};

struct DiagnosticBanner {
    bool active = false;
    bool last_good_preserved = false;
    std::string panel_id;
    std::string module;
    uint32_t line = 0;
    uint32_t col = 0;
    std::string message;
    std::string fix_action_target = "ai.fix_script_error";
};

class UiLocalStateMap {
public:
    UiLocalStateMap() = default;

    [[nodiscard]] const KeyedWidgetState* find(std::string_view key) const noexcept;
    [[nodiscard]] KeyedWidgetState& get_or_create(std::string_view key);

    void set_draft(
        std::string_view key,
        std::string_view text,
        uint32_t caret,
        uint32_t sel_start = 0,
        uint32_t sel_end = 0);
    void set_scroll(std::string_view key, float y);
    void set_split_ratio(std::string_view key, float ratio, float min_ratio = 0.1f, float max_ratio = 0.9f);
    void set_sort(std::string_view key, std::string_view col, bool desc);
    void set_filter(std::string_view key, std::string_view text);
    void set_selected(std::string_view key, std::string_view selected);
    void set_active_tab(std::string_view key, std::string_view tab_key);
    void set_expanded(std::string_view key, bool expanded);
    void set_checked(std::string_view key, bool checked);
    void set_custom_json(std::string_view key, std::string_view json_val);

    void set_focused_key(std::string_view key);
    [[nodiscard]] std::string_view focused_key() const noexcept { return focused_key_; }

    void seed_defaults_if_missing(std::string_view local_defaults_json);
    void clear() noexcept;
    [[nodiscard]] size_t size() const noexcept { return states_.size(); }

    // L6 Swap Handover serialization with CRC-32C integrity protection.
    [[nodiscard]] std::vector<uint8_t> save_handover() const;
    [[nodiscard]] bool restore_handover(const std::vector<uint8_t>& blob, std::string& out_error);

private:
    std::map<std::string, KeyedWidgetState, std::less<>> states_;
    std::string focused_key_;
};

class UiReconciler {
public:
    UiReconciler() = default;

    void reserve(size_t node_cap) { rendered_.reserve(node_cap); }

    void reconcile(
        const UiNodeArena& arena,
        UiLocalStateMap& local_state,
        float viewport_height_px = 720.0f);

    [[nodiscard]] const std::vector<ReconciledNode>& nodes() const noexcept { return rendered_; }
    [[nodiscard]] size_t rendered_capacity() const noexcept { return rendered_.capacity(); }
    [[nodiscard]] const ReconciledNode* find_by_key(std::string_view key) const noexcept;

private:
    std::vector<ReconciledNode> rendered_;
};

struct PanelEvalOutcome {
    bool ok = false;
    bool used_last_good = false;
    uint64_t live_revision = 0;
    uint64_t starlark_steps = 0;
    uint64_t duration_us = 0;
    std::string error;
};

struct CommandDispatchResult {
    bool ok = false;
    bool needs_confirmation = false;
    bool capability_denied = false;
    std::string handler_result_json;
    std::string trace_action;
    std::string error;
};

class UiPanelRuntime {
public:
    UiPanelRuntime(std::string panel_id, std::string module_name, std::string fn_name);

    void reserve_steady_state(
        size_t bytes_cap = 256u * 1024u,
        size_t node_cap = 2048u,
        size_t prop_cap = 8192u,
        size_t child_cap = 2048u,
        size_t string_cap = 4096u,
        size_t utf8_cap = 128u * 1024u);

    [[nodiscard]] PanelEvalOutcome evaluate(
        const nexus::starlark::StarlarkHost& host,
        std::string_view ctx_json,
        const LockedUiPolicy& policy,
        float viewport_height_px = 720.0f,
        std::optional<nexus::starlark::EvalLimits> limits = std::nullopt);

    // Direct binary decode + policy + reconcile path (also used by microbenchmarks).
    [[nodiscard]] bool ingest_encoded_arena(
        const uint8_t* data,
        size_t len,
        const LockedUiPolicy& policy,
        std::string& out_error,
        float viewport_height_px = 720.0f);

    void record_compile_failure(
        std::string_view error,
        std::string_view module,
        uint32_t line,
        uint32_t col);

    [[nodiscard]] bool should_wake_on_store_write(std::string_view mutated_key) const noexcept;

    [[nodiscard]] CommandDispatchResult dispatch_action(
        const nexus::starlark::StarlarkHost& host,
        const UiAction& action,
        const LockedUiPolicy& policy,
        const std::set<std::string, std::less<>>& allowed_capabilities,
        bool confirmed);

    [[nodiscard]] CommandDispatchResult dispatch_command(
        const nexus::starlark::StarlarkHost& host,
        std::string_view command_id,
        std::string_view args_json,
        const LockedUiPolicy& policy,
        const std::set<std::string, std::less<>>& allowed_capabilities,
        bool confirmed);

    [[nodiscard]] const std::string& panel_id() const noexcept { return panel_id_; }
    [[nodiscard]] const std::string& module_name() const noexcept { return module_name_; }
    [[nodiscard]] const std::string& fn_name() const noexcept { return fn_name_; }
    [[nodiscard]] bool has_last_good() const noexcept { return has_last_good_; }
    [[nodiscard]] uint64_t live_revision() const noexcept { return live_revision_; }
    [[nodiscard]] uint64_t eval_count() const noexcept { return eval_count_; }
    [[nodiscard]] const UiNodeArena& last_good() const noexcept { return last_good_; }
    [[nodiscard]] const UiReconciler& reconciler() const noexcept { return reconciler_; }
    [[nodiscard]] UiLocalStateMap& local_state() noexcept { return local_state_; }
    [[nodiscard]] const UiLocalStateMap& local_state() const noexcept { return local_state_; }
    [[nodiscard]] const DiagnosticBanner& banner() const noexcept { return banner_; }
    [[nodiscard]] ArenaCapacitySnapshot staging_capacity() const noexcept { return staging_arena_.capacity_snapshot(); }
    [[nodiscard]] size_t staging_bytes_capacity() const noexcept { return staging_bytes_.capacity(); }

private:
    void ensure_error_fallback_rendered(float viewport_height_px = 720.0f);

    std::string panel_id_;
    std::string module_name_;
    std::string fn_name_;

    bool has_last_good_ = false;
    uint64_t live_revision_ = 0;
    uint64_t eval_count_ = 0;

    std::vector<uint8_t> staging_bytes_;
    std::string ctx_scratch_;
    std::string err_scratch_;

    UiNodeArena last_good_;
    UiNodeArena staging_arena_;
    UiLocalStateMap local_state_;
    UiReconciler reconciler_;
    DiagnosticBanner banner_;
};

[[nodiscard]] uint32_t crc32c_compute(const uint8_t* data, size_t len) noexcept;

} // namespace nexus::ui_kit
