// Engine Layer A11: 240 Hz Declarative Widget Arena Renderer, Layout Solver,
// Spatial Hit-Test Grid, Focus & Keyboard Router, and Starlark DiagnosticBanner.
// Designed for ZERO steady-state heap allocations per frame via FrameArena bump allocation.
#pragma once

#include "chrome.h"
#include "client_lock.h"
#include "status.h"
#include "transcript.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace nexus::app::window {

inline constexpr std::uint32_t kInvalidNode = 0xFFFFFFFFu;

enum class WidgetKind : std::uint8_t {
    Column,
    Row,
    Stack,
    Split,
    Grid,
    Scroll,
    Card,
    Section,
    Collapsible,
    Tabs,
    Modal,
    Toolbar,
    Text,
    Badge,
    Markdown,
    CodeDiff,
    KvList,
    DataTable,
    EmptyState,
    CursorPip,
    KnightRider,
    Meter,
    Sparkline,
    LogStream,
    TerminalSlot,
    Composer,
    Button,
    Toggle,
    Segmented,
    Select,
    TextInput,
    SearchInput,
};

const char* widget_kind_name(WidgetKind kind) noexcept;

enum class Justify : std::uint8_t {
    Start,
    Center,
    End,
    SpaceBetween,
};

enum class TextAlign : std::uint8_t {
    Start,
    Center,
    End,
};

struct Rect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    bool contains(float px, float py) const noexcept {
        return px >= x && py >= y && px < (x + w) && py < (y + h);
    }
};

struct WidgetStyle {
    float fixed_w = 0.0f;
    float fixed_h = 0.0f;
    float min_w = 0.0f;
    float min_h = 0.0f;
    float flex_grow = 0.0f;
    float gap = 6.0f;
    float padding = 8.0f;
    float radius = 8.0f;
    float border_width = 1.0f;
    float split_ratio = 0.5f;
    std::uint16_t grid_cols = 2;
    Justify justify = Justify::Start;
    TextAlign text_align = TextAlign::Start;
    std::uint32_t fill_rgba = 0x1E2228FFu;
    std::uint32_t border_rgba = 0x282A2EFFu;
    std::uint32_t text_rgba = 0xF3F3F3FFu;
    std::uint32_t accent_rgba = 0x5CB4EFFF;
};

struct WidgetNode {
    std::uint32_t id = 0;
    std::uint32_t parent = kInvalidNode;
    std::uint32_t first_child = kInvalidNode;
    std::uint32_t next_sibling = kInvalidNode;
    std::uint32_t child_count = 0;

    WidgetKind kind = WidgetKind::Column;
    WidgetStyle style;

    bool visible = true;
    bool enabled = true;
    bool focusable = false;
    bool interactive = false;
    bool checked = false;       // Toggle / Collapsible expanded
    bool split_vertical = false;
    bool modal_open = false;
    bool menu_popup_open = false; // Select / tab session menu / account menu / phone menu / picker open

    std::string label;
    std::string text;
    std::string action_id;
    std::size_t caret_offset = 0;
    std::size_t selection_anchor = 0;

    // Virtualized Scroll / Data / Meter / Sparkline / Cursor fields:
    float scroll_y = 0.0f;
    float row_height = 24.0f;
    std::uint32_t total_rows = 0;
    float meter_value = 0.0f;       // [0..1]
    std::uint32_t active_index = 0; // Tabs / Segmented / Select
    std::vector<float> series;      // Sparkline normalized [0..1] samples
    sync::CursorLook cursor_look = sync::CursorLook::Grey;
    std::uint32_t cursor_agents = 1;
    std::uint64_t session_id = 0;
};

struct DiagnosticBannerState {
    bool active = false;
    std::uint32_t panel_widget_id = 0;
    std::string panel_name;
    std::string summary;
    std::string error_detail;
    bool last_good_kept = true;
};

class WidgetTree {
public:
    void clear() noexcept;
    std::uint32_t add_node(WidgetNode node, std::uint32_t parent_idx = kInvalidNode);
    const std::vector<WidgetNode>& nodes() const noexcept { return nodes_; }
    std::vector<WidgetNode>& nodes_mut() noexcept { return nodes_; }
    std::uint32_t root() const noexcept { return nodes_.empty() ? kInvalidNode : 0u; }

private:
    std::vector<WidgetNode> nodes_;
};

// Linear bump allocator reset once per frame: ZERO steady-state heap allocations during 240 Hz rendering!
class FrameArena {
public:
    explicit FrameArena(std::size_t capacity_bytes = 4u * 1024u * 1024u);

    void reserve_bytes(std::size_t capacity_bytes);
    void reset() noexcept;

    template <typename T>
    T* alloc_raw_array(std::size_t count) noexcept {
        static_assert(std::is_trivially_destructible_v<T>, "FrameArena items must be trivially destructible");
        if (count == 0 || storage_.empty()) return nullptr;
        constexpr std::size_t align = alignof(T);
        const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(storage_.data());
        const std::uintptr_t cur = base + used_;
        const std::uintptr_t aligned = (cur + (align - 1)) & ~(align - 1);
        const std::size_t pad = static_cast<std::size_t>(aligned - cur);
        if (count > (std::numeric_limits<std::size_t>::max)() / sizeof(T)) {
            overflowed_ = true;
            return nullptr;
        }
        const std::size_t bytes = count * sizeof(T);
        if (used_ + pad > storage_.size() || bytes > storage_.size() - (used_ + pad)) {
            overflowed_ = true;
            return nullptr;
        }
        used_ += pad + bytes;
        if (used_ > peak_used_) peak_used_ = used_;
        return reinterpret_cast<T*>(aligned);
    }

    template <typename T>
    T* alloc_array(std::size_t count) noexcept {
        T* ptr = alloc_raw_array<T>(count);
        if (ptr != nullptr) {
            for (std::size_t i = 0; i < count; ++i) {
                new (ptr + i) T();
            }
        }
        return ptr;
    }

    std::size_t capacity_bytes() const noexcept { return storage_.size(); }
    std::size_t used_bytes() const noexcept { return used_; }
    std::size_t peak_used_bytes() const noexcept { return peak_used_; }
    bool overflowed() const noexcept { return overflowed_; }

private:
    std::vector<std::uint8_t> storage_;
    std::size_t used_ = 0;
    std::size_t peak_used_ = 0;
    bool overflowed_ = false;
};

enum class DrawCmdKind : std::uint8_t {
    FillRect,
    RoundedRect,
    StrokeRect,
    TextRun,
    BadgePill,
    CursorCell,
    KnightRiderLamp,
    MeterFill,
    SparklineSegment,
    DiagnosticOverlay,
    LockScreenOverlay,
    PromptCaret,
    PromptSelection,
    ClipPush,
    ClipPop,
};

struct DrawCmd {
    DrawCmdKind kind = DrawCmdKind::FillRect;
    Rect rect;
    float radius = 0.0f;
    float stroke_w = 1.0f;
    std::uint32_t rgba = 0;
    std::uint32_t secondary_rgba = 0;
    std::uint32_t widget_id = 0;
    std::uint32_t aux_u32 = 0;
    float aux_f32 = 0.0f;
    float x2 = 0.0f;
    float y2 = 0.0f;
    std::string_view text;
    TextAlign text_align = TextAlign::Start;
};

enum class HitRole : std::uint8_t {
    Widget,
    DiagnosticSendToAi,
    LockUnlockPrompt,
};

struct HitEntry {
    Rect rect;
    std::uint32_t widget_id = 0;
    std::uint32_t z_order = 0;
    HitRole role = HitRole::Widget;
    std::uint32_t diag_index = 0;
    std::string_view action_id;
};

struct LayoutBox {
    Rect rect;
    bool visible = false;
    std::uint32_t first_virtual_row = 0;
    std::uint32_t last_virtual_row = 0;
};

struct RenderedFrame {
    bool locked = false;
    bool content_blanked = false;
    std::size_t node_count = 0;
    const LayoutBox* boxes = nullptr;
    std::size_t cmd_count = 0;
    const DrawCmd* cmds = nullptr;
    std::size_t hit_count = 0;
    const HitEntry* hits = nullptr;
    std::size_t focus_count = 0;
    const std::uint32_t* focus_ids = nullptr;
    std::uint32_t focused_widget_id = kInvalidNode;
    std::size_t arena_used_bytes = 0;
    bool arena_overflow = false;
};

enum class KeyCode : std::uint16_t {
    None,
    Tab,
    Enter,
    Space,
    Escape,
    Backspace,
    Left,
    Right,
    Up,
    Down,
    CharK,
    CharT,
    CharW,
    CharF,
    CharH,
};

struct KeyEvent {
    KeyCode key = KeyCode::None;
    bool shift = false;
    bool super_or_cmd = false;
    bool ctrl = false;
    bool alt = false;
    bool mac_mode = true;
};

enum class UiActionKind : std::uint8_t {
    None,
    ActivateWidget,
    FocusChanged,
    SendDiagnosticToAi,
    DismissModal,
    ShortcutQuickSwitcher,
    ShortcutNewTerminal,
    ShortcutCloseTab,
    ShortcutUndoCloseTab,
    ShortcutFind,
    ShortcutToggleHideMode,
    PromptUnlock,
    BlockedWhileLocked,
};

struct UiAction {
    UiActionKind kind = UiActionKind::None;
    std::uint32_t widget_id = kInvalidNode;
    std::string_view action_id;
    std::uint32_t diag_index = 0;
};

enum class ShiftMatch : std::uint8_t {
    Ignore,        // Matches regardless of Shift (preserves v2 Command-Shift-K/W/F/H)
    RequireFalse,  // Matches only when Shift is NOT held (e.g. Command+T new_terminal)
    RequireTrue,   // Matches only when Shift IS held (e.g. Command+Shift+T undo_close_tab)
};

struct KeyBindingEntry {
    KeyCode key = KeyCode::None;
    bool primary_mod = false;  // Cmd on macOS, Ctrl/Alt on Linux/Windows
    ShiftMatch shift = ShiftMatch::Ignore;
    bool locked = false;       // Locked bindings (hide_mode_keys, ui_keys.dismiss) refuse override
    UiActionKind kind = UiActionKind::None;
    const char* action_id = "";
};

// Key-binding table for WidgetRenderer::route_key, initialised at startup from the shipped
// config.json defaults (window_keys / ui_keys) with locked hide_mode, dismiss, and Command+Escape stop.
class KeyBindingTable {
public:
    static constexpr std::size_t kEntryCount = 8;

    KeyBindingTable() noexcept;

    // Override a non-locked action's key chord. Returns false if action_id is unknown, locked,
    // or if the target chord collides with any locked binding (Command+H, Escape, Command+Escape).
    bool override_binding(std::string_view action_id, KeyCode key, bool primary_mod, ShiftMatch shift) noexcept;
    bool override_binding(std::string_view action_id, KeyCode key, bool primary_mod, bool shift) noexcept {
        return override_binding(action_id, key, primary_mod, shift ? ShiftMatch::RequireTrue : ShiftMatch::RequireFalse);
    }

    // Clear all unlocked bindings while keeping locked bindings (Command+H, Escape, Command+Escape).
    void clear_unlocked() noexcept;

    // Load startup defaults and optional config.json overrides (window_keys chord->action, ui_keys action->chord).
    // Actions not routed by WidgetRenderer (submit, queue, paste, tab_*, zoom_*, etc.) are ignored cleanly.
    // Returns false only if an override attempts to change a locked action or take over a locked key.
    bool apply_config_json(std::string_view config_json) noexcept;

    // Clear previously-configured unlocked bindings and apply the full canonical config_json from bindings.star.
    // Returns false if config_json contains neither window_keys nor ui_keys, or if a locked binding conflict occurs.
    bool reload_config_json(std::string_view config_json) noexcept;

    // Resolve a shortcut key press through the table.
    bool match_shortcut(const KeyEvent& ev, UiAction& out) const noexcept;

    // True when ev matches the locked dismiss binding (Escape).
    bool matches_dismiss(const KeyEvent& ev) const noexcept;

private:
    bool collides_with_locked(KeyCode key, bool primary_mod, ShiftMatch shift) const noexcept;
    KeyBindingEntry entries_[kEntryCount];
};

class WidgetRenderer {
public:
    static constexpr std::size_t kGridDim = 16;
    static constexpr std::size_t kMaxDrawCmds = 32768;
    static constexpr std::size_t kMaxHits = 8192;
    static constexpr std::size_t kMaxGridLinks = 32768;

    explicit WidgetRenderer(std::size_t arena_bytes = 4u * 1024u * 1024u);

    // Zero steady-state heap allocations during render_frame!
    RenderedFrame render_frame(const WidgetTree& tree,
                               const DiagnosticBannerState* diagnostics,
                               std::size_t diagnostic_count,
                               const ClientLock& lock,
                               const ResponsiveMetrics& metrics,
                               std::uint64_t anim_step = 0);

    // O(1) spatial grid hit test over last rendered frame.
    const HitEntry* hit_test(float px, float py) const noexcept;
    UiAction handle_pointer_click(float px, float py, const ClientLock& lock);
    UiAction route_key(const KeyEvent& ev,
                       const WidgetTree& tree,
                       const ClientLock& lock,
                       const ResponsiveMetrics& metrics);

    std::uint32_t focused_widget_id() const noexcept { return focused_widget_id_; }
    void set_focused_widget_id(std::uint32_t id) noexcept { focused_widget_id_ = id; }
    std::uint32_t prompt_widget_id() const noexcept { return prompt_widget_id_; }
    void set_prompt_widget_id(std::uint32_t id) noexcept { prompt_widget_id_ = id; }
    KeyBindingTable& key_bindings() noexcept { return key_bindings_; }
    const KeyBindingTable& key_bindings() const noexcept { return key_bindings_; }
    void set_active_modal_id(std::uint32_t id) noexcept { active_modal_id_ = id; }
    std::uint32_t active_modal_id() const noexcept { return active_modal_id_; }
    void set_active_menu_open(bool open) noexcept { active_menu_open_ = open; }
    bool active_menu_open() const noexcept { return active_menu_open_; }
    bool has_open_menu_or_popup(const WidgetTree& tree) const noexcept;

    const FrameArena& arena() const noexcept { return arena_; }

private:
    void solve_node(const WidgetTree& tree, std::uint32_t idx, Rect bounds, const ResponsiveMetrics& metrics);
    void paint_node(const WidgetTree& tree,
                    std::uint32_t idx,
                    const DiagnosticBannerState* diagnostics,
                    std::size_t diagnostic_count,
                    const ResponsiveMetrics& metrics,
                    std::uint64_t anim_step);
    void push_cmd(const DrawCmd& cmd) noexcept;
    void push_hit(const HitEntry& hit) noexcept;
    void push_focus(std::uint32_t wid) noexcept;

    FrameArena arena_;
    float last_vp_w_ = 1000.0f;
    float last_vp_h_ = 780.0f;

    LayoutBox* boxes_ = nullptr;
    std::size_t node_count_ = 0;

    DrawCmd* cmds_ = nullptr;
    std::size_t cmd_count_ = 0;
    std::size_t cmd_cap_ = 0;

    HitEntry* hits_ = nullptr;
    std::size_t hit_count_ = 0;
    std::size_t hit_cap_ = 0;

    std::uint32_t* grid_heads_ = nullptr;
    std::uint32_t* link_hit_idx_ = nullptr;
    std::uint32_t* link_next_ = nullptr;
    std::size_t link_count_ = 0;
    std::size_t link_cap_ = 0;

    std::uint32_t* focus_ids_ = nullptr;
    std::size_t focus_count_ = 0;
    std::size_t focus_cap_ = 0;

    std::uint32_t focused_widget_id_ = kInvalidNode;
    std::uint32_t prompt_widget_id_ = kInvalidNode;
    std::uint32_t active_modal_id_ = kInvalidNode;
    std::uint32_t pre_popup_focus_id_ = kInvalidNode;
    bool active_menu_open_ = false;
    bool popup_active_in_frame_ = false;
    KeyBindingTable key_bindings_{};
};

}  // namespace nexus::app::window
