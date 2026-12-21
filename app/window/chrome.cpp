#include "chrome.h"

#include <algorithm>
#include <iterator>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <cmath>
#include <ctime>
#include <cstdio>
#include <utility>

namespace nexus::app::window {

const char* form_factor_name(FormFactor ff) noexcept {
    switch (ff) {
    case FormFactor::Desktop: return "desktop";
    case FormFactor::Tablet: return "tablet";
    case FormFactor::Phone: return "phone";
    }
    return "desktop";
}

const char* tab_group_name(TabGroup g) noexcept {
    switch (g) {
    case TabGroup::Dashboard: return "dashboards";
    case TabGroup::Ai: return "ais";
    case TabGroup::Terminal: return "terminals";
    }
    return "ais";
}

namespace {

std::string local_clock_text() {
    const auto now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    if (localtime_s(&local, &now) != 0) return {};
#else
    if (!localtime_r(&now, &local)) return {};
#endif
    constexpr const char* days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    constexpr const char* months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                      "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    char text[64];
    std::snprintf(text, sizeof text, "%s %d %s %d:%02d %s", days[local.tm_wday], local.tm_mday,
                  months[local.tm_mon], (local.tm_hour + 11) % 12 + 1, local.tm_min,
                  local.tm_hour < 12 ? "AM" : "PM");
    return text;
}

int group_rank(TabGroup g) noexcept {
    switch (g) {
    case TabGroup::Dashboard: return 0;
    case TabGroup::Ai: return 1;
    case TabGroup::Terminal: return 2;
    }
    return 1;
}

float estimate_tab_width(const TabState& t, const ChromeConfig& cfg, FormFactor ff) noexcept {
    const float k = (ff == FormFactor::Desktop) ? cfg.zoom_k : cfg.default_zoom_mobile;
    const float label_w = std::max(32.0f, static_cast<float>(t.title.size()) * 8.2f * k);
    float w = std::max(cfg.tab_style.min_tab_width * k, label_w + 2.0f * cfg.tab_style.padding_x);
    if (cfg.tab_style.show_tab_pips && (t.working_agents > 0 || t.unread_count > 0)) {
        w += 14.0f * k;
    }
    if (ff != FormFactor::Desktop) {
        w = std::max(w, cfg.min_touch_target);
    }
    return std::max(w, t.width_pt * k);
}

}  // namespace

Status TabStrip::validate_config(const ChromeConfig& cfg) const {
    if (cfg.tab_style.height < 12.0f || cfg.tab_style.height > 256.0f) {
        return Status::refused("tab_style.height out of range [12, 256]");
    }
    if (cfg.tab_style.tab_height < 10.0f || cfg.tab_style.tab_height > 256.0f) {
        return Status::refused("tab_style.tab_height out of range [10, 256]");
    }
    if (cfg.tab_style.selected_radius < 0.0f || cfg.tab_style.selected_radius > 64.0f) {
        return Status::refused("tab_style.selected_radius out of range [0, 64]");
    }
    if (cfg.tablet_edge < 0.0f || cfg.tablet_edge > 200.0f) {
        return Status::refused("ui_style.tablet_edge out of range [0, 200]");
    }
    if (cfg.scanner_share_percent < 1.0f || cfg.scanner_share_percent > 100.0f) {
        return Status::refused("ui_style.scanner_share_percent out of range [1, 100]");
    }
    return Status::ok();
}

std::size_t TabStrip::group_insert_index(TabGroup group) const {
    const int rank = group_rank(group);
    std::size_t i = 0;
    while (i < tabs_.size() && group_rank(tabs_[i].group) <= rank) {
        ++i;
    }
    return i;
}

std::pair<std::size_t, std::size_t> TabStrip::group_bounds(TabGroup group) const {
    std::size_t first = tabs_.size();
    std::size_t last = tabs_.size();
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        if (tabs_[i].group == group) {
            if (first == tabs_.size()) first = i;
            last = i + 1;
        }
    }
    return {first, last};
}

namespace {

bool normalize_short_lowercase_name(std::string_view raw, std::string& out) {
    std::size_t b = 0;
    std::size_t e = raw.size();
    while (b < e && (raw[b] == ' ' || raw[b] == '\t' || raw[b] == '\r' || raw[b] == '\n')) ++b;
    while (e > b && (raw[e - 1] == ' ' || raw[e - 1] == '\t' || raw[e - 1] == '\r' || raw[e - 1] == '\n')) --e;
    if (b >= e || (e - b) > 64) return false;
    out.clear();
    out.reserve(e - b);
    for (std::size_t i = b; i < e; ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c < 0x20 || c == 0x7F) return false;
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return true;
}

}  // namespace

Status TabStrip::add_tab(TabState tab) {
    if (tab.tab_id == 0) return Status::refused("tab_id must be non-zero");
    if (tab.title.size() > 512) return Status::refused("tab title exceeds 512 bytes (R/3.2.5)");
    if (find_tab(tab.tab_id) != nullptr) return Status::refused("duplicate tab_id");
    const std::size_t idx = group_insert_index(tab.group);
    const std::uint64_t tid = tab.tab_id;
    tabs_.insert(tabs_.begin() + static_cast<std::ptrdiff_t>(idx), std::move(tab));
    if (active_tab_id_ == 0) active_tab_id_ = tid;
    return Status::ok();
}

Status TabStrip::add_background_tab(TabState tab) {
    if (tab.tab_id == 0) return Status::refused("tab_id must be non-zero");
    if (tab.title.size() > 512) return Status::refused("tab title exceeds 512 bytes (R/3.2.5)");
    if (find_tab(tab.tab_id) != nullptr) return Status::refused("duplicate tab_id");
    const std::size_t idx = group_insert_index(tab.group);
    tabs_.insert(tabs_.begin() + static_cast<std::ptrdiff_t>(idx), std::move(tab));
    return Status::ok();
}

std::uint64_t TabStrip::roster_tab_id(std::string_view ai) const noexcept {
    const auto same_ai = [ai](const TabState& tab) {
        return tab.group == TabGroup::Ai && !tab.ai_opened_secondary && tab.title == ai;
    };
    const auto visible = std::find_if(tabs_.begin(), tabs_.end(), same_ai);
    if (visible != tabs_.end()) return visible->tab_id;
    const auto closed = std::find_if(undo_stack_.rbegin(), undo_stack_.rend(),
        [&](const ClosedEntry& entry) { return same_ai(entry.tab); });
    return closed == undo_stack_.rend() ? 0 : closed->tab.tab_id;
}

Status TabStrip::reconcile_roster_tabs(const std::vector<TabState>& roster) {
    const auto is_primary = [](const TabState& tab) {
        return tab.group == TabGroup::Ai && !tab.ai_opened_secondary;
    };
    std::unordered_map<std::uint64_t, const TabState*> incoming;
    std::unordered_set<std::uint64_t> sessions;
    incoming.reserve(roster.size());
    sessions.reserve(roster.size());
    for (const TabState& tab : roster) {
        if (!is_primary(tab) || tab.tab_id == 0 || tab.session_id == 0 ||
            tab.title.empty() || tab.title.size() > 512) {
            return Status::refused("roster tabs need primary AI identity and a title of 1-512 bytes");
        }
        if (!incoming.emplace(tab.tab_id, &tab).second || !sessions.insert(tab.session_id).second) {
            return Status::conflict("duplicate roster tab or session ID");
        }
    }

    // Reject identity conflicts before touching either the visible tabs or the undo stack.
    const auto conflicts = [&](const TabState& tab) {
        return incoming.count(tab.tab_id) != 0 && !is_primary(tab);
    };
    if (std::any_of(tabs_.begin(), tabs_.end(), conflicts) ||
        std::any_of(undo_stack_.begin(), undo_stack_.end(),
                    [&](const ClosedEntry& entry) { return conflicts(entry.tab); })) {
        return Status::conflict("roster tab ID belongs to a non-roster tab");
    }

    const auto departed = [&](const TabState& tab) {
        return is_primary(tab) && incoming.count(tab.tab_id) == 0;
    };
    const std::size_t old_size = tabs_.size();
    const auto active = std::find_if(tabs_.begin(), tabs_.end(),
                                     [&](const TabState& tab) { return tab.tab_id == active_tab_id_; });
    const bool active_missing = active == tabs_.end();
    const bool active_removed = !active_missing && departed(*active);
    const std::size_t fallback_index = static_cast<std::size_t>(std::count_if(
        tabs_.begin(), active, [&](const TabState& tab) { return !departed(tab); }));

    // Detach departed tabs from close history so undo cannot reopen a removed AI.
    tabs_.erase(std::remove_if(tabs_.begin(), tabs_.end(), departed), tabs_.end());
    undo_stack_.erase(std::remove_if(undo_stack_.begin(), undo_stack_.end(),
                                     [&](const ClosedEntry& entry) { return departed(entry.tab); }),
                      undo_stack_.end());

    const auto keep = [&](TabState& tab) {
        const auto it = incoming.find(tab.tab_id);
        if (it == incoming.end()) return;
        tab.title = it->second->title;
        incoming.erase(it);
    };
    for (TabState& tab : tabs_) keep(tab);
    for (ClosedEntry& entry : undo_stack_) keep(entry.tab);

    const bool order_changed = tabs_.size() != old_size || !incoming.empty();
    if (!incoming.empty()) {
        std::vector<TabState> added;
        added.reserve(incoming.size());
        for (const TabState& tab : roster) {
            if (incoming.count(tab.tab_id) != 0) added.push_back(tab);
        }
        const auto index = static_cast<std::ptrdiff_t>(group_insert_index(TabGroup::Ai));
        tabs_.insert(tabs_.begin() + index,
                     std::make_move_iterator(added.begin()), std::make_move_iterator(added.end()));
    }
    if (order_changed) cancel_drag();
    if (active_removed || active_missing) {
        active_tab_id_ = tabs_.empty() ? 0 :
            tabs_[active_removed ? std::min(fallback_index, tabs_.size() - 1) : 0].tab_id;
    }
    return Status::ok();
}

Status TabStrip::open_ai_named_session(std::uint64_t tab_id,
                                       std::uint64_t session_id,
                                       std::string name,
                                       std::string brief) {
    if (tab_id == 0) return Status::refused("tab_id must be non-zero");
    if (session_id == 0) return Status::refused("session_id must be non-zero");
    if (brief.size() > 16384) return Status::refused("session brief exceeds 16 KiB");
    std::string normalized_title;
    if (!normalize_short_lowercase_name(name, normalized_title)) {
        return Status::refused("AI named session title must be non-empty <= 64 printable chars");
    }
    TabState tab;
    tab.tab_id = tab_id;
    tab.session_id = session_id;
    tab.group = TabGroup::Ai;
    tab.title = std::move(normalized_title);
    tab.closable = true;
    tab.ai_opened_secondary = true;
    tab.auto_close_on_turn_end = false;
    tab.brief = std::move(brief);
    return add_background_tab(std::move(tab));
}

Status TabStrip::select_tab(std::uint64_t tab_id) {
    if (find_tab(tab_id) == nullptr) return Status::not_found("unknown tab_id");
    active_tab_id_ = tab_id;
    return Status::ok();
}

Status TabStrip::close_tab(std::uint64_t tab_id) {
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        if (tabs_[i].tab_id == tab_id) {
            if (!tabs_[i].closable) return Status::refused("tab is pinned/non-closable");
            undo_stack_.push_back(ClosedEntry{tabs_[i], i});
            tabs_.erase(tabs_.begin() + static_cast<std::ptrdiff_t>(i));
            if (active_tab_id_ == tab_id) {
                if (tabs_.empty()) {
                    active_tab_id_ = 0;
                } else {
                    const std::size_t next = std::min(i, tabs_.size() - 1);
                    active_tab_id_ = tabs_[next].tab_id;
                }
            }
            if (drag_.tab_id == tab_id) drag_ = DragReorderState{};
            return Status::ok();
        }
    }
    return Status::not_found("unknown tab_id");
}

Status TabStrip::undo_close_tab(std::uint64_t* out_restored_id) {
    if (undo_stack_.empty()) return Status::not_found("undo-close stack is empty");
    ClosedEntry entry = std::move(undo_stack_.back());
    undo_stack_.pop_back();
    if (find_tab(entry.tab.tab_id) != nullptr) {
        return Status::conflict("restored tab_id already present");
    }
    const auto [g_first, g_last] = group_bounds(entry.tab.group);
    std::size_t insert_at = entry.index;
    if (g_first < tabs_.size()) {
        insert_at = std::clamp(entry.index, g_first, g_last);
    } else {
        insert_at = group_insert_index(entry.tab.group);
    }
    const std::uint64_t tid = entry.tab.tab_id;
    tabs_.insert(tabs_.begin() + static_cast<std::ptrdiff_t>(insert_at), std::move(entry.tab));
    active_tab_id_ = tid;
    if (out_restored_id != nullptr) *out_restored_id = tid;
    return Status::ok();
}

Status TabStrip::move_tab(std::uint64_t tab_id, std::size_t to_index) {
    std::size_t from = tabs_.size();
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        if (tabs_[i].tab_id == tab_id) {
            from = i;
            break;
        }
    }
    if (from == tabs_.size()) return Status::not_found("unknown tab_id");
    const auto [g_first, g_last] = group_bounds(tabs_[from].group);
    const std::size_t max_pos = g_last > 0 ? g_last - 1 : 0;
    const std::size_t clamped = std::clamp(to_index, g_first, max_pos);
    if (from == clamped) return Status::ok();
    TabState item = std::move(tabs_[from]);
    tabs_.erase(tabs_.begin() + static_cast<std::ptrdiff_t>(from));
    tabs_.insert(tabs_.begin() + static_cast<std::ptrdiff_t>(clamped), std::move(item));
    return Status::ok();
}

Status TabStrip::set_tab_activity(std::uint64_t tab_id, std::uint32_t working_agents, std::uint32_t unread_count) {
    TabState* t = find_tab_mut(tab_id);
    if (t == nullptr) return Status::not_found("unknown tab_id");
    t->working_agents = working_agents;
    t->unread_count = unread_count;
    return Status::ok();
}

Status TabStrip::set_tab_draft(std::uint64_t tab_id, std::string draft_text, float scroll_y,
                               std::size_t sel_start, std::size_t sel_end) {
    TabState* t = find_tab_mut(tab_id);
    if (t == nullptr) return Status::not_found("unknown tab_id");
    t->draft_text = std::move(draft_text);
    t->scroll_y = std::max(0.0f, scroll_y);
    t->selection_start = sel_start;
    t->selection_end = sel_end;
    return Status::ok();
}

void TabStrip::begin_drag(std::uint64_t tab_id, float pointer_x, const ChromeConfig& cfg, float viewport_w, SafeInsets safe) {
    if (!cfg.tab_style.reorder_tabs || find_tab(tab_id) == nullptr) {
        drag_ = DragReorderState{};
        return;
    }
    drag_ = DragReorderState{};
    drag_.active = true;
    drag_.armed = false;
    drag_.tab_id = tab_id;
    drag_.start_x = pointer_x;
    drag_.current_x = pointer_x;
    update_drag(pointer_x, cfg, viewport_w, safe);
}

void TabStrip::update_drag(float pointer_x, const ChromeConfig& cfg, float viewport_w, SafeInsets safe) {
    if (!drag_.active) return;
    drag_.current_x = pointer_x;
    if (std::abs(pointer_x - drag_.start_x) >= cfg.tab_style.drag_arm_threshold) {
        drag_.armed = true;
    }
    if (!drag_.armed) return;
    const TabState* dragged = find_tab(drag_.tab_id);
    if (dragged == nullptr) {
        drag_ = DragReorderState{};
        return;
    }
    const StripLayout lay = compute_layout(cfg, viewport_w, safe, FormFactor::Desktop);
    const auto [g_first, g_last] = group_bounds(dragged->group);
    if (g_first >= lay.tabs.size()) return;
    std::size_t target = g_last - 1;
    float marker_x = lay.tabs[g_last - 1].x + lay.tabs[g_last - 1].w;
    for (std::size_t i = g_first; i < g_last; ++i) {
        const float mid = lay.tabs[i].x + 0.5f * lay.tabs[i].w;
        if (pointer_x < mid) {
            target = i;
            marker_x = lay.tabs[i].x;
            break;
        }
    }
    drag_.target_index = target;
    drag_.marker_x = marker_x;
}

Status TabStrip::commit_drag() {
    if (!drag_.active) return Status::ok();
    const std::uint64_t tid = drag_.tab_id;
    const bool armed = drag_.armed;
    const std::size_t target = drag_.target_index;
    drag_ = DragReorderState{};
    if (!armed) return select_tab(tid);
    Status s = move_tab(tid, target);
    if (!s.is_ok()) return s;
    return select_tab(tid);
}

void TabStrip::cancel_drag() { drag_ = DragReorderState{}; }

void TabStrip::clear_undo_stack() { undo_stack_.clear(); }

std::vector<TabState> TabStrip::undo_tabs() const {
    std::vector<TabState> out;
    out.reserve(undo_stack_.size());
    for (const ClosedEntry& e : undo_stack_) out.push_back(e.tab);
    return out;
}

void TabStrip::replace_all(std::vector<TabState> tabs, std::uint64_t active_id, std::vector<TabState> closed_stack) {
    lane_ = {};
    tabs_ = std::move(tabs);
    std::stable_sort(tabs_.begin(), tabs_.end(),
                     [](const TabState& a, const TabState& b) { return group_rank(a.group) < group_rank(b.group); });
    active_tab_id_ = active_id;
    if (find_tab(active_tab_id_) == nullptr && !tabs_.empty()) active_tab_id_ = tabs_[0].tab_id;
    undo_stack_.clear();
    for (std::size_t i = 0; i < closed_stack.size(); ++i) {
        undo_stack_.push_back(ClosedEntry{std::move(closed_stack[i]), i});
    }
    drag_ = DragReorderState{};
}

const TabState* TabStrip::active_tab() const noexcept { return find_tab(active_tab_id_); }

TabState* TabStrip::find_tab_mut(std::uint64_t tab_id) noexcept {
    for (TabState& t : tabs_) {
        if (t.tab_id == tab_id) return &t;
    }
    return nullptr;
}

const TabState* TabStrip::find_tab(std::uint64_t tab_id) const noexcept {
    for (const TabState& t : tabs_) {
        if (t.tab_id == tab_id) return &t;
    }
    return nullptr;
}

ClockBudget budget_clock(float lane, float selected_width, float advance,
                         float margin_left, float margin_right) noexcept {
    const float room = std::max(0.0f, lane - selected_width);
    const float right = std::clamp(margin_right, 0.0f, room);
    const float left = std::clamp(margin_left, 0.0f, room - right);
    const float width = std::clamp(advance, 0.0f, std::max(0.0f, room - right - left));
    return {left, right, width, std::max(0.0f, lane - (left + right + width))};
}

float reveal_offset(float previous, float left, float right, float lane_width) noexcept {
    return std::min(left, std::max(previous, right - lane_width));
}

TabRect StripLayout::clipped_tab(const TabRect& tab) const noexcept {
    TabRect clipped = tab;
    clipped.x = std::clamp(tab.x, lane_x, lane_x + lane_width);
    clipped.w = std::max(0.0f, std::min(tab.x + tab.w, lane_x + lane_width) - clipped.x);
    return clipped;
}

void TabStrip::scroll_by(float delta) noexcept {
    if (std::isfinite(delta)) lane_.offset = std::max(0.0f, lane_.offset + delta);
}

StripLayout TabStrip::compute_layout(const ChromeConfig& cfg, float viewport_w, SafeInsets safe, FormFactor ff) const {
    StripLayout out;
    if (ff == FormFactor::Phone || !cfg.tab_style.show_tabs) {
        return out;
    }
    const float k = (ff == FormFactor::Desktop) ? cfg.zoom_k : cfg.default_zoom_mobile;
    out.visible = true;
    out.strip_height = cfg.tab_style.height * k;
    out.pill_height = std::min(cfg.tab_style.tab_height, cfg.tab_style.height) * k;
    if (ff == FormFactor::Tablet) {
        out.pill_height = std::max(out.pill_height, cfg.min_touch_target);
        out.strip_height = std::max(out.strip_height, out.pill_height + 6.0f);
    }
    out.strip_y = safe.top + cfg.tab_style.strip_border_height;
    out.divider_y = out.strip_y + out.strip_height;
    out.divider_height = cfg.tab_style.tab_divider_height;
    out.header_height = cfg.tab_style.strip_border_height + out.strip_height + out.divider_height;

    const float pill_y = out.strip_y + 0.5f * (out.strip_height - out.pill_height);
    out.lane_x = safe.left;
    out.lane_width = std::max(0.0f, viewport_w - safe.right - safe.left);
    float x = (ff == FormFactor::Tablet) ? cfg.tablet_edge : cfg.tab_style.leading * k;
    float selected_left = 0.0f;
    float selected_right = 0.0f;
    const float gap = cfg.tab_style.gap * k;
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        const TabState& t = tabs_[i];
        float w = estimate_tab_width(t, cfg, ff);
        if (t.tab_id == active_tab_id_) {
            if (!cfg.account_caption.empty()) {
                out.account_caption = cfg.account_caption;
                // Match the title advance estimate, allowing room for the button insets and arrow.
                out.account_width = (8.2f * static_cast<float>(out.account_caption.size()) + 28.0f) * k;
                w = std::max(w, out.account_width + 2.0f * cfg.tab_style.padding_x * k);
            }
            selected_left = x;
            selected_right = x + w;
        }
        TabRect r;
        r.tab_id = t.tab_id;
        r.group = t.group;
        r.x = x;
        r.y = pill_y;
        r.w = w;
        r.h = out.pill_height;
        r.selected = (t.tab_id == active_tab_id_);
        r.working_agents = t.working_agents;
        r.unread_count = t.unread_count;
        r.working = cfg.tab_style.show_tab_pips && (t.working_agents > 0);
        r.unread = cfg.tab_style.show_tab_pips && (t.unread_count > 0);
        out.tabs.push_back(r);
        x += w + gap;
    }

    if (ff == FormFactor::Tablet && cfg.is_ipados && cfg.can_open_terminal) {
        out.show_plus = true;
        out.plus_x = x;
        out.plus_w = cfg.min_touch_target;
        x += out.plus_w;
    } else if (!tabs_.empty()) {
        x -= gap;
    } else {
        x = 0.0f;
    }
    // R014: iOS/iPadOS/Android show no clock in the header; macOS/Windows/Linux desktop keeps it.
    if (ff == FormFactor::Desktop && cfg.show_overlay_clock) {
        out.clock_text = cfg.clock_text ? *cfg.clock_text : local_clock_text();
        out.show_clock = !out.clock_text.empty();
        if (out.show_clock) {
            const float advance = std::ceil(static_cast<float>(out.clock_text.size()) * 8.2f * k);
            const float reserve = cfg.tab_style.reserve_width ? selected_right - selected_left : 0.0f;
            const auto budget = budget_clock(out.lane_width, reserve, advance,
                                              cfg.clock_margin_left * k, cfg.clock_margin_right * k);
            out.lane_width = budget.lane_after;
            out.clock_x = out.lane_x + out.lane_width + budget.margin_left;
            out.clock_width = budget.width;
        }
    }
    // Reveal in this frame's lane, without fighting manual scrolling on subsequent frames.
    out.scroll_range = std::max(0.0f, x - out.lane_width);
    if (tabs_.empty()) {
        lane_ = {};
    } else if (lane_.selected_id != active_tab_id_ || lane_.width != out.lane_width ||
               lane_.selected_right != selected_right) {
        lane_ = {reveal_offset(lane_.offset, selected_left, selected_right, out.lane_width),
                 out.lane_width, selected_right, active_tab_id_};
    }
    lane_.offset = std::clamp(lane_.offset, 0.0f, out.scroll_range);
    out.scroll_offset = lane_.offset;
    const float origin = out.lane_x - out.scroll_offset;
    for (auto& tab : out.tabs) tab.x += origin;
    if (out.account_width > 0.0f) {
        out.account_x = origin + selected_left + cfg.tab_style.padding_x * k;
    }
    if (out.show_plus) out.plus_x += origin;
    if (drag_.active && drag_.armed) {
        out.show_drop_marker = true;
        out.drop_marker_x = drag_.marker_x;
    }
    return out;
}

ResponsiveMetrics compute_responsive_metrics(const ChromeConfig& cfg,
                                             FormFactor ff,
                                             float viewport_w,
                                             float viewport_h,
                                             SafeInsets safe,
                                             bool phone_in_tab,
                                             bool voice_bar_enabled) {
    ResponsiveMetrics m;
    m.form_factor = ff;
    m.viewport_w = std::max(100.0f, viewport_w);
    m.viewport_h = std::max(100.0f, viewport_h);
    m.safe = safe;
    m.zoom_k = (ff == FormFactor::Desktop) ? cfg.zoom_k : cfg.default_zoom_mobile;
    m.scanner_share_percent = std::clamp(cfg.scanner_share_percent, 1.0f, 100.0f);

    const float usable_w = std::max(60.0f, m.viewport_w - safe.left - safe.right);
    if (ff == FormFactor::Desktop) {
        m.show_tab_strip = cfg.tab_style.show_tabs;
        m.show_clock = cfg.show_overlay_clock && (!cfg.clock_text || !cfg.clock_text->empty());
        m.reply_width_percent = std::clamp(cfg.prompt_width_percent, 10.0f, 100.0f);
        m.person_bubble_max_percent = std::min(50.0f, cfg.person_bubble_max_percent);
        m.panel_width = m.viewport_w * (m.reply_width_percent / 100.0f);
        m.content_left = safe.left + 0.5f * (usable_w - m.panel_width);
        m.content_right = m.content_left + m.panel_width;
        m.min_target_pt = 26.0f;
        m.focus_prompt_each_frame = true;
    } else if (ff == FormFactor::Tablet) {
        m.show_tab_strip = cfg.tab_style.show_tabs;
        m.show_clock = false;  // R014
        const float edge = cfg.tablet_edge;
        const float tablet_w = (m.viewport_w > 2.0f * edge) ? (m.viewport_w - 2.0f * edge) : usable_w;
        m.panel_width = std::min(usable_w, tablet_w);
        m.reply_width_percent = cfg.mobile_full_width_replies ? 100.0f : cfg.prompt_width_percent;
        m.person_bubble_max_percent = cfg.mobile_full_width_replies ? 100.0f : cfg.person_bubble_max_percent;
        m.content_left = safe.left + 0.5f * (usable_w - m.panel_width);
        m.content_right = m.content_left + m.panel_width;
        m.min_target_pt = std::max(44.0f, cfg.min_touch_target);
        m.focus_prompt_each_frame = true;
    } else {
        m.show_tab_strip = false;
        m.show_clock = false;  // R014
        m.show_phone_list = !phone_in_tab;
        m.show_phone_back_bar = phone_in_tab;
        m.phone_back_bar_h = phone_in_tab ? std::max(44.0f, cfg.min_touch_target) : 0.0f;
        m.show_voice_bar = voice_bar_enabled;
        m.voice_bar_h = voice_bar_enabled ? std::max(48.0f, cfg.min_touch_target + 4.0f) : 0.0f;
        m.panel_width = usable_w;
        m.reply_width_percent = cfg.mobile_full_width_replies ? 100.0f : cfg.prompt_width_percent;
        m.person_bubble_max_percent = cfg.mobile_full_width_replies ? 100.0f : cfg.person_bubble_max_percent;
        m.content_left = safe.left;
        m.content_right = m.viewport_w - safe.right;
        m.min_target_pt = std::max(44.0f, cfg.min_touch_target);
        m.focus_prompt_each_frame = false;
    }
    const float header_h = m.show_tab_strip
                               ? (cfg.tab_style.strip_border_height + cfg.tab_style.height * m.zoom_k +
                                  cfg.tab_style.tab_divider_height)
                               : m.phone_back_bar_h;
    m.content_top = safe.top + header_h;
    m.content_bottom = std::max(m.content_top, m.viewport_h - safe.bottom - m.voice_bar_h);
    return m;
}

}  // namespace nexus::app::window
