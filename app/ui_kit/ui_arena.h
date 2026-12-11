#pragma once

#include "ui_theme_tokens.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::ui_kit {

inline constexpr uint32_t kNxuiMagic = 0x4955584Eu; // "NXUI" LE
inline constexpr uint32_t kNxuiVersion = 1u;

inline constexpr size_t kNxuiHeaderBytes = 60u;
inline constexpr size_t kNxuiNodeBytes = 52u;
inline constexpr size_t kNxuiPropBytes = 16u;
inline constexpr size_t kNxuiCommandBytes = 32u;
inline constexpr size_t kNxuiActionBytes = 20u;
inline constexpr size_t kNxuiSpanBytes = 8u;

struct UiNode {
    WidgetKind kind = WidgetKind::Column;
    Tone tone = Tone::Default;
    uint16_t flags = 0;
    uint32_t id = 0;
    uint32_t key_str = kInvalidIdx;
    uint32_t label_str = kInvalidIdx;
    uint32_t value_str = kInvalidIdx;
    uint32_t action_idx = kInvalidIdx;
    uint32_t parent_idx = kInvalidIdx;
    uint32_t child_start = 0;
    uint32_t child_count = 0;
    uint32_t prop_start = 0;
    uint32_t prop_count = 0;
    float metric_a = 0.0f;
    float metric_b = 0.0f;

    [[nodiscard]] bool has_flag(NodeFlag f) const noexcept {
        return (flags & static_cast<uint16_t>(f)) != 0;
    }
};

struct UiProp {
    uint32_t key_str = kInvalidIdx;
    PropType type = PropType::Null;
    uint64_t raw = 0;

    [[nodiscard]] std::optional<bool> as_bool() const noexcept {
        if (type != PropType::Bool) {
            return std::nullopt;
        }
        return raw != 0;
    }

    [[nodiscard]] std::optional<int64_t> as_i64() const noexcept {
        if (type != PropType::I64) {
            return std::nullopt;
        }
        return static_cast<int64_t>(raw);
    }

    [[nodiscard]] std::optional<double> as_f64() const noexcept;
};

struct UiCommand {
    uint32_t id_str = kInvalidIdx;
    uint32_t title_str = kInvalidIdx;
    uint32_t handler_str = kInvalidIdx;
    uint32_t shortcut_str = kInvalidIdx;
    uint32_t capability_str = kInvalidIdx;
    uint32_t confirm_str = kInvalidIdx;
    uint32_t trace_action_str = kInvalidIdx;
    bool palette = true;
};

struct UiAction {
    IntentKind kind = IntentKind::Command;
    bool has_confirm = false;
    uint32_t target_str = kInvalidIdx;
    uint32_t payload_str = kInvalidIdx;
    uint32_t confirm_title_str = kInvalidIdx;
    uint32_t confirm_body_str = kInvalidIdx;
};

struct UiStringSpan {
    uint32_t offset = 0;
    uint32_t len = 0;
};

struct ArenaCapacitySnapshot {
    size_t nodes_cap = 0;
    size_t child_indices_cap = 0;
    size_t props_cap = 0;
    size_t watches_cap = 0;
    size_t commands_cap = 0;
    size_t actions_cap = 0;
    size_t spans_cap = 0;
    size_t utf8_cap = 0;
    size_t visit_cap = 0;

    [[nodiscard]] bool operator==(const ArenaCapacitySnapshot& other) const noexcept {
        return nodes_cap == other.nodes_cap &&
               child_indices_cap == other.child_indices_cap &&
               props_cap == other.props_cap &&
               watches_cap == other.watches_cap &&
               commands_cap == other.commands_cap &&
               actions_cap == other.actions_cap &&
               spans_cap == other.spans_cap &&
               utf8_cap == other.utf8_cap &&
               visit_cap == other.visit_cap;
    }

    [[nodiscard]] bool operator!=(const ArenaCapacitySnapshot& other) const noexcept {
        return !(*this == other);
    }
};

class UiNodeArena {
public:
    UiNodeArena() = default;

    void reserve_for_steady_state(
        size_t node_cap,
        size_t prop_cap,
        size_t child_cap,
        size_t string_cap,
        size_t utf8_cap,
        size_t watch_cap = 32,
        size_t cmd_cap = 64,
        size_t action_cap = 256);

    void clear() noexcept;

    // Synthesize a minimal, valid error-panel tree when a view fails at startup before any good
    // tree exists (game.md H7: never leave a blank panel with no visible error).
    void build_error_fallback(std::string_view surface_id, std::string_view title, std::string_view message);

    [[nodiscard]] bool decode_from(const uint8_t* data, size_t len, std::string& out_error);
    [[nodiscard]] bool decode_from(const std::vector<uint8_t>& bytes, std::string& out_error) {
        return decode_from(bytes.data(), bytes.size(), out_error);
    }

    [[nodiscard]] bool validate_policy(
        const LockedUiPolicy& policy,
        std::string& out_violation) const;

    [[nodiscard]] bool valid() const noexcept { return valid_; }
    [[nodiscard]] uint32_t root_idx() const noexcept { return root_idx_; }
    [[nodiscard]] std::string_view surface_id() const noexcept { return str(surface_id_str_); }
    [[nodiscard]] std::string_view title() const noexcept { return str(title_str_); }
    [[nodiscard]] std::string_view local_defaults_json() const noexcept { return str(local_defaults_str_); }
    [[nodiscard]] std::string_view tokens_json() const noexcept { return str(tokens_json_str_); }

    [[nodiscard]] std::string_view str(uint32_t idx) const noexcept;
    [[nodiscard]] std::string_view prop_str(const UiProp& p) const noexcept;

    [[nodiscard]] const std::vector<UiNode>& nodes() const noexcept { return nodes_; }
    [[nodiscard]] const std::vector<uint32_t>& child_indices() const noexcept { return child_indices_; }
    [[nodiscard]] const std::vector<UiProp>& props() const noexcept { return props_; }
    [[nodiscard]] const std::vector<uint32_t>& watches() const noexcept { return watches_; }
    [[nodiscard]] const std::vector<UiCommand>& commands() const noexcept { return commands_; }
    [[nodiscard]] const std::vector<UiAction>& actions() const noexcept { return actions_; }

    [[nodiscard]] std::optional<uint32_t> find_node_by_key(std::string_view key) const noexcept;
    [[nodiscard]] const UiProp* find_prop(uint32_t node_idx, std::string_view prop_key) const noexcept;
    [[nodiscard]] const UiCommand* find_command(std::string_view cmd_id) const noexcept;
    [[nodiscard]] const UiCommand* find_command_by_shortcut(std::string_view shortcut) const noexcept;
    [[nodiscard]] bool watches_match(std::string_view mutated_key) const noexcept;

    [[nodiscard]] ArenaCapacitySnapshot capacity_snapshot() const noexcept;

private:
    bool valid_ = false;
    uint32_t surface_id_str_ = kInvalidIdx;
    uint32_t title_str_ = kInvalidIdx;
    uint32_t local_defaults_str_ = kInvalidIdx;
    uint32_t tokens_json_str_ = kInvalidIdx;
    uint32_t root_idx_ = kInvalidIdx;

    std::vector<UiNode> nodes_;
    std::vector<uint32_t> child_indices_;
    std::vector<UiProp> props_;
    std::vector<uint32_t> watches_;
    std::vector<UiCommand> commands_;
    std::vector<UiAction> actions_;
    std::vector<UiStringSpan> spans_;
    std::vector<char> utf8_;

    // Reusable DFS validation buffers to guarantee 0 steady-state heap allocations.
    mutable std::vector<uint8_t> visit_state_;
    mutable std::vector<uint32_t> dfs_stack_;
};

} // namespace nexus::ui_kit
