// Engine Layer A11: Chrome, Compact Tab Strip (R238), Tab Groups, Undo-Close & Responsive Form Factor.
// Conforms to docs/ui-spec/03-chrome.md, 05-prompt-entry.md, and 11-toolkit.md.
#pragma once

#include "status.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::window {

using Status = nexus::app::store::Status;

enum class FormFactor : std::uint8_t {
    Desktop,
    Tablet,
    Phone,
};

enum class TabGroup : std::uint8_t {
    Dashboard,
    Ai,
    Terminal,
};

const char* form_factor_name(FormFactor ff) noexcept;
const char* tab_group_name(TabGroup g) noexcept;

struct SafeInsets {
    float top = 0.0f;
    float left = 0.0f;
    float bottom = 0.0f;
    float right = 0.0f;
};

struct TabStyleConfig {
    float height = 52.0f;               // R238 default strip height (12..256)
    float tab_height = 42.0f;           // R238 compact pill height (10..256)
    float selected_radius = 8.0f;       // 0..64
    float gap = 8.0f;
    float leading = 22.4f;
    float padding_x = 13.0f;            // toolkit fixed horizontal padding
    float strip_border_height = 1.0f;   // 1 px top rule, not scaled by k
    float tab_divider_height = 2.0f;    // 2 px divider under strip, not scaled by k
    float min_tab_width = 72.0f;
    float drag_arm_threshold = 4.0f;    // toolkit 4 pt drag threshold
    float drop_bar_width = 2.0f;        // 2 pt accent drop marker
    std::uint32_t bg_color = 0x000000FFu;
    std::uint32_t selected_fill = 0x86C5FF80u;
    std::uint32_t selected_ink = 0xFFFFFFFFu;
    std::uint32_t ink = 0x999999FFu;
    std::uint32_t divider_color = 0x686868FFu;
    std::uint32_t accent_color = 0x5CB4EFFF;
    bool show_tabs = true;
    bool reorder_tabs = true;
    bool show_tab_pips = true;
    bool reserve_width = true;
};

struct ChromeConfig {
    TabStyleConfig tab_style;
    float zoom_k = 1.0f;
    float default_zoom_mobile = 0.8f;
    float tablet_edge = 20.0f;
    float tablet_threshold_pt = 600.0f;
    float prompt_width_percent = 66.0f;
    float person_bubble_max_percent = 50.0f;
    float scanner_share_percent = 66.666667f;  // R246: 2/3 matching AI reply width
    float footer_padding = 12.0f;
    float min_touch_target = 44.0f;
    bool mobile_full_width_replies = true;
    bool is_ipados = false;
    bool can_open_terminal = true;
    bool show_overlay_clock = true;  // desktop only
    // An absent override uses the local desktop calendar. An empty string hides it.
    std::optional<std::string> clock_text;
    float clock_margin_left = 16.0f;
    float clock_margin_right = 22.4f;
    std::string account_caption;  // selected tab only
};

struct TabState {
    std::uint64_t tab_id = 0;
    std::uint64_t session_id = 0;
    TabGroup group = TabGroup::Ai;
    std::string title;
    std::uint32_t working_agents = 0;
    std::uint32_t unread_count = 0;
    bool dirty = false;
    bool closable = true;
    float width_pt = 96.0f;

    // Preserved across close/undo-close and L7 swap handover:
    float scroll_y = 0.0f;
    std::string draft_text;
    std::size_t selection_start = 0;
    std::size_t selection_end = 0;

    // R242: secondary AI-opened named sessions (never steal focus, never auto-close on turn end):
    bool ai_opened_secondary = false;
    bool auto_close_on_turn_end = false;
    std::string brief;
};

struct TabRect {
    std::uint64_t tab_id = 0;
    TabGroup group = TabGroup::Ai;
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    bool selected = false;
    bool working = false;
    bool unread = false;
    std::uint32_t working_agents = 0;
    std::uint32_t unread_count = 0;
};

struct ClockBudget {
    float margin_left;
    float margin_right;
    float width;
    float lane_after;
};

ClockBudget budget_clock(float lane, float selected_width, float advance,
                         float margin_left, float margin_right) noexcept;
float reveal_offset(float previous, float left, float right, float lane_width) noexcept;

struct StripLayout {
    bool visible = false;
    float header_height = 0.0f;
    float strip_y = 0.0f;
    float strip_height = 0.0f;
    float pill_height = 0.0f;
    float divider_y = 0.0f;
    float divider_height = 0.0f;
    bool show_clock = false;
    float clock_x = 0.0f;
    bool show_plus = false;
    float plus_x = 0.0f;
    float plus_w = 0.0f;
    bool show_drop_marker = false;
    float drop_marker_x = 0.0f;
    // Full pill bounds in window coordinates, including offscreen siblings.
    std::vector<TabRect> tabs;
    float lane_x = 0.0f;
    float lane_width = 0.0f;
    float scroll_offset = 0.0f;
    float scroll_range = 0.0f;
    float clock_width = 0.0f;
    std::string clock_text;
    float account_x = 0.0f;
    float account_width = 0.0f;
    std::string account_caption;

    TabRect clipped_tab(const TabRect& tab) const noexcept;
};

enum class VoiceBarPhase : std::uint8_t {
    Hidden,
    Idle,
    Recording,
    Transcribing,
    Trouble,
};

struct ResponsiveMetrics {
    FormFactor form_factor = FormFactor::Desktop;
    float viewport_w = 1000.0f;
    float viewport_h = 780.0f;
    SafeInsets safe;
    float zoom_k = 1.0f;
    float content_left = 0.0f;
    float content_right = 0.0f;
    float content_top = 0.0f;
    float content_bottom = 0.0f;
    float panel_width = 0.0f;
    float reply_width_percent = 66.0f;
    float person_bubble_max_percent = 50.0f;
    float scanner_share_percent = 66.666667f;
    float min_target_pt = 26.0f;
    bool show_tab_strip = true;
    bool show_phone_list = false;
    bool show_phone_back_bar = false;
    float phone_back_bar_h = 0.0f;
    bool show_voice_bar = false;
    float voice_bar_h = 0.0f;
    bool show_clock = true;
    bool focus_prompt_each_frame = true;
};

struct DragReorderState {
    bool active = false;
    bool armed = false;
    std::uint64_t tab_id = 0;
    float start_x = 0.0f;
    float current_x = 0.0f;
    std::size_t target_index = 0;
    float marker_x = 0.0f;
};

class TabStrip {
public:
    TabStrip() = default;

    [[nodiscard]] Status validate_config(const ChromeConfig& cfg) const;
    [[nodiscard]] Status add_tab(TabState tab);
    [[nodiscard]] Status add_background_tab(TabState tab);

    // Apply a complete primary AI roster keyed by stable tab IDs.
    // Existing tabs retain their selected sessions, order and undo-close state.
    [[nodiscard]] Status reconcile_roster_tabs(const std::vector<TabState>& roster);
    std::uint64_t roster_tab_id(std::string_view ai) const noexcept;
    [[nodiscard]] Status open_ai_named_session(std::uint64_t tab_id,
                                               std::uint64_t session_id,
                                               std::string name,
                                               std::string brief);
    [[nodiscard]] Status select_tab(std::uint64_t tab_id);
    [[nodiscard]] Status close_tab(std::uint64_t tab_id);
    [[nodiscard]] Status undo_close_tab(std::uint64_t* out_restored_id = nullptr);
    [[nodiscard]] Status move_tab(std::uint64_t tab_id, std::size_t to_index);
    [[nodiscard]] Status set_tab_activity(std::uint64_t tab_id, std::uint32_t working_agents, std::uint32_t unread_count);
    [[nodiscard]] Status set_tab_draft(std::uint64_t tab_id, std::string draft_text, float scroll_y,
                                       std::size_t sel_start = 0, std::size_t sel_end = 0);

    // Drag-reorder lifecycle (4 pt arm threshold, 2 pt accent drop marker, Escape cancels).
    void begin_drag(std::uint64_t tab_id, float pointer_x, const ChromeConfig& cfg, float viewport_w, SafeInsets safe);
    void update_drag(float pointer_x, const ChromeConfig& cfg, float viewport_w, SafeInsets safe);
    [[nodiscard]] Status commit_drag();
    void cancel_drag();

    void clear_undo_stack();
    void replace_all(std::vector<TabState> tabs, std::uint64_t active_id, std::vector<TabState> closed_stack);

    const std::vector<TabState>& tabs() const noexcept { return tabs_; }
    std::vector<TabState> undo_tabs() const;
    std::uint64_t active_tab_id() const noexcept { return active_tab_id_; }
    const TabState* active_tab() const noexcept;
    TabState* find_tab_mut(std::uint64_t tab_id) noexcept;
    const TabState* find_tab(std::uint64_t tab_id) const noexcept;
    const DragReorderState& drag_state() const noexcept { return drag_; }

    void scroll_by(float delta) noexcept;
    StripLayout compute_layout(const ChromeConfig& cfg, float viewport_w, SafeInsets safe, FormFactor ff) const;

private:
    struct ClosedEntry {
        TabState tab;
        std::size_t index = 0;
    };

    std::size_t group_insert_index(TabGroup group) const;
    std::pair<std::size_t, std::size_t> group_bounds(TabGroup group) const;

    std::vector<TabState> tabs_;
    std::vector<ClosedEntry> undo_stack_;
    std::uint64_t active_tab_id_ = 0;
    DragReorderState drag_;
    struct LaneState {
        float offset = 0.0f;
        float width = 0.0f;
        float selected_right = 0.0f;
        std::uint64_t selected_id = 0;
    };
    mutable LaneState lane_;  // last displayed strip, independent of tab/session content
};

ResponsiveMetrics compute_responsive_metrics(const ChromeConfig& cfg,
                                             FormFactor ff,
                                             float viewport_w,
                                             float viewport_h,
                                             SafeInsets safe,
                                             bool phone_in_tab,
                                             bool voice_bar_enabled);

}  // namespace nexus::app::window
