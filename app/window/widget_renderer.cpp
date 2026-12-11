#include "widget_renderer.h"
#include "generated_bindings_fallback.h"
#include "transcript.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace nexus::app::window {

const char* widget_kind_name(WidgetKind kind) noexcept {
    switch (kind) {
    case WidgetKind::Column: return "column";
    case WidgetKind::Row: return "row";
    case WidgetKind::Stack: return "stack";
    case WidgetKind::Split: return "split";
    case WidgetKind::Grid: return "grid";
    case WidgetKind::Scroll: return "scroll";
    case WidgetKind::Card: return "card";
    case WidgetKind::Section: return "section";
    case WidgetKind::Collapsible: return "collapsible";
    case WidgetKind::Tabs: return "tabs";
    case WidgetKind::Modal: return "modal";
    case WidgetKind::Toolbar: return "toolbar";
    case WidgetKind::Text: return "text";
    case WidgetKind::Badge: return "badge";
    case WidgetKind::Markdown: return "markdown";
    case WidgetKind::CodeDiff: return "code_diff";
    case WidgetKind::KvList: return "kv_list";
    case WidgetKind::DataTable: return "data_table";
    case WidgetKind::EmptyState: return "empty_state";
    case WidgetKind::CursorPip: return "cursor_pip";
    case WidgetKind::KnightRider: return "knight_rider";
    case WidgetKind::Meter: return "meter";
    case WidgetKind::Sparkline: return "sparkline";
    case WidgetKind::LogStream: return "log_stream";
    case WidgetKind::TerminalSlot: return "terminal_slot";
    case WidgetKind::Composer: return "composer";
    case WidgetKind::Button: return "button";
    case WidgetKind::Toggle: return "toggle";
    case WidgetKind::Segmented: return "segmented";
    case WidgetKind::Select: return "select";
    case WidgetKind::TextInput: return "text_input";
    case WidgetKind::SearchInput: return "search_input";
    }
    return "unknown";
}

void WidgetTree::clear() noexcept { nodes_.clear(); }

std::uint32_t WidgetTree::add_node(WidgetNode node, std::uint32_t parent_idx) {
    const auto idx = static_cast<std::uint32_t>(nodes_.size());
    node.id = idx;
    node.parent = parent_idx;
    node.first_child = kInvalidNode;
    node.next_sibling = kInvalidNode;
    node.child_count = 0;
    nodes_.push_back(std::move(node));
    if (parent_idx < idx) {
        WidgetNode& p = nodes_[parent_idx];
        ++p.child_count;
        if (p.first_child == kInvalidNode) {
            p.first_child = idx;
        } else {
            std::uint32_t tail = p.first_child;
            while (nodes_[tail].next_sibling != kInvalidNode) {
                tail = nodes_[tail].next_sibling;
            }
            nodes_[tail].next_sibling = idx;
        }
    }
    return idx;
}

FrameArena::FrameArena(std::size_t capacity_bytes) { reserve_bytes(capacity_bytes); }

void FrameArena::reserve_bytes(std::size_t capacity_bytes) {
    storage_.assign(std::max<std::size_t>(4096, capacity_bytes), 0);
    used_ = 0;
    peak_used_ = 0;
    overflowed_ = false;
}

void FrameArena::reset() noexcept {
    used_ = 0;
    overflowed_ = false;
}

WidgetRenderer::WidgetRenderer(std::size_t arena_bytes) : arena_(arena_bytes) {}

void WidgetRenderer::push_cmd(const DrawCmd& cmd) noexcept {
    if (cmds_ == nullptr || cmd_count_ >= cmd_cap_) return;
    cmds_[cmd_count_++] = cmd;
}

void WidgetRenderer::push_hit(const HitEntry& hit) noexcept {
    if (hits_ == nullptr || hit_count_ >= hit_cap_ || hit.rect.w <= 0.0f || hit.rect.h <= 0.0f) return;
    const std::uint32_t hidx = static_cast<std::uint32_t>(hit_count_);
    hits_[hit_count_++] = hit;

    if (grid_heads_ == nullptr || link_hit_idx_ == nullptr || link_next_ == nullptr) return;
    const float cell_w = std::max(1.0f, last_vp_w_ / static_cast<float>(kGridDim));
    const float cell_h = std::max(1.0f, last_vp_h_ / static_cast<float>(kGridDim));
    const std::size_t x0 = static_cast<std::size_t>(std::clamp(static_cast<int>(hit.rect.x / cell_w), 0, static_cast<int>(kGridDim - 1)));
    const std::size_t x1 = static_cast<std::size_t>(
        std::clamp(static_cast<int>((hit.rect.x + hit.rect.w) / cell_w), 0, static_cast<int>(kGridDim - 1)));
    const std::size_t y0 = static_cast<std::size_t>(std::clamp(static_cast<int>(hit.rect.y / cell_h), 0, static_cast<int>(kGridDim - 1)));
    const std::size_t y1 = static_cast<std::size_t>(
        std::clamp(static_cast<int>((hit.rect.y + hit.rect.h) / cell_h), 0, static_cast<int>(kGridDim - 1)));

    for (std::size_t gy = y0; gy <= y1; ++gy) {
        for (std::size_t gx = x0; gx <= x1; ++gx) {
            if (link_count_ >= link_cap_) return;
            const std::size_t cell = gy * kGridDim + gx;
            const std::uint32_t link = static_cast<std::uint32_t>(link_count_++);
            link_hit_idx_[link] = hidx;
            link_next_[link] = grid_heads_[cell];
            grid_heads_[cell] = link;
        }
    }
}

void WidgetRenderer::push_focus(std::uint32_t wid) noexcept {
    if (focus_ids_ == nullptr || focus_count_ >= focus_cap_) return;
    focus_ids_[focus_count_++] = wid;
}

bool WidgetRenderer::has_open_menu_or_popup(const WidgetTree& tree) const noexcept {
    if (active_modal_id_ != kInvalidNode || active_menu_open_) return true;
    const auto& nodes = tree.nodes();
    for (const WidgetNode& n : nodes) {
        if (!n.visible) continue;
        if (n.kind == WidgetKind::Modal && n.modal_open) return true;
        if (n.menu_popup_open) return true;
    }
    return false;
}

void WidgetRenderer::solve_node(const WidgetTree& tree, std::uint32_t idx, Rect bounds, const ResponsiveMetrics& metrics) {
    const auto& nodes = tree.nodes();
    if (idx >= nodes.size() || !nodes[idx].visible) return;
    const WidgetNode& node = nodes[idx];

    if (node.kind == WidgetKind::Modal && !node.modal_open) {
        boxes_[idx].visible = false;
        return;
    }

    // Clamp interactive controls to >= min_target_pt on Tablet / Phone form factors (11-mobile-voice / 03-chrome).
    if (metrics.form_factor != FormFactor::Desktop &&
        (node.interactive || node.kind == WidgetKind::Button || node.kind == WidgetKind::Toggle ||
         node.kind == WidgetKind::Segmented || node.kind == WidgetKind::Select ||
         node.kind == WidgetKind::TextInput || node.kind == WidgetKind::SearchInput ||
         node.kind == WidgetKind::Tabs)) {
        bounds.w = std::max(bounds.w, std::min(metrics.viewport_w, metrics.min_target_pt));
        bounds.h = std::max(bounds.h, metrics.min_target_pt);
    }

    boxes_[idx].rect = bounds;
    boxes_[idx].visible = true;

    const bool allow_focus = (!popup_active_in_frame_ || node.kind != WidgetKind::Composer) &&
                             (active_modal_id_ == kInvalidNode || active_modal_id_ == idx || node.parent == active_modal_id_);
    if (node.focusable && allow_focus) {
        push_focus(idx);
    }

    const float pad = node.style.padding;
    const Rect inner{
        bounds.x + pad,
        bounds.y + pad,
        std::max(0.0f, bounds.w - 2.0f * pad),
        std::max(0.0f, bounds.h - 2.0f * pad),
    };

    if (node.kind == WidgetKind::Scroll && node.row_height > 0.0f && node.total_rows > 0) {
        const std::uint32_t first = static_cast<std::uint32_t>(std::max(0.0f, std::floor(node.scroll_y / node.row_height)));
        const std::uint32_t visible_cnt =
            static_cast<std::uint32_t>(std::ceil(std::max(1.0f, inner.h) / node.row_height)) + 2u;
        boxes_[idx].first_virtual_row = std::min(first, node.total_rows);
        boxes_[idx].last_virtual_row = std::min(node.total_rows, boxes_[idx].first_virtual_row + visible_cnt);
    }

    if (node.first_child == kInvalidNode) return;
    if (node.kind == WidgetKind::Collapsible && !node.checked) return;

    // Count visible children + total flex_grow cleanly without any heap allocation:
    std::uint32_t vis_count = 0;
    float total_flex = 0.0f;
    float total_fixed_main = 0.0f;
    const bool horiz = (node.kind == WidgetKind::Row || node.kind == WidgetKind::Toolbar ||
                        node.kind == WidgetKind::Tabs || node.kind == WidgetKind::Segmented ||
                        (node.kind == WidgetKind::Split && !node.split_vertical));
    const float gap = node.style.gap;
    for (std::uint32_t c = node.first_child; c != kInvalidNode; c = nodes[c].next_sibling) {
        if (!nodes[c].visible) continue;
        if (nodes[c].kind == WidgetKind::Modal && !nodes[c].modal_open) continue;
        ++vis_count;
        const float fg = nodes[c].style.flex_grow;
        total_flex += fg;
        if (fg <= 0.0f) {
            const float fdim = horiz ? nodes[c].style.fixed_w : nodes[c].style.fixed_h;
            total_fixed_main += (fdim > 0.0f ? fdim : (horiz ? 80.0f : 32.0f));
        }
    }
    if (vis_count == 0) return;

    if (node.kind == WidgetKind::Stack || node.kind == WidgetKind::Card || node.kind == WidgetKind::Section) {
        for (std::uint32_t c = node.first_child; c != kInvalidNode; c = nodes[c].next_sibling) {
            solve_node(tree, c, inner, metrics);
        }
        return;
    }

    if (node.kind == WidgetKind::Split && vis_count >= 2) {
        const std::uint32_t c0 = node.first_child;
        const std::uint32_t c1 = nodes[c0].next_sibling;
        const float ratio = std::clamp(node.style.split_ratio, 0.1f, 0.9f);
        if (node.split_vertical) {
            const float h0 = std::max(0.0f, (inner.h - gap) * ratio);
            const float h1 = std::max(0.0f, inner.h - gap - h0);
            solve_node(tree, c0, Rect{inner.x, inner.y, inner.w, h0}, metrics);
            solve_node(tree, c1, Rect{inner.x, inner.y + h0 + gap, inner.w, h1}, metrics);
        } else {
            const float w0 = std::max(0.0f, (inner.w - gap) * ratio);
            const float w1 = std::max(0.0f, inner.w - gap - w0);
            solve_node(tree, c0, Rect{inner.x, inner.y, w0, inner.h}, metrics);
            solve_node(tree, c1, Rect{inner.x + w0 + gap, inner.y, w1, inner.h}, metrics);
        }
        return;
    }

    if (node.kind == WidgetKind::Grid) {
        const std::uint32_t cols = std::max<std::uint32_t>(1, node.style.grid_cols);
        const std::uint32_t rows_cnt = (vis_count + cols - 1u) / cols;
        const float cw = std::max(1.0f, (inner.w - gap * static_cast<float>(cols - 1u)) / static_cast<float>(cols));
        const float ch = std::max(24.0f, (inner.h - gap * static_cast<float>(rows_cnt - 1u)) / static_cast<float>(rows_cnt));
        std::uint32_t i = 0;
        for (std::uint32_t c = node.first_child; c != kInvalidNode; c = nodes[c].next_sibling) {
            if (!nodes[c].visible) continue;
            const std::uint32_t gx = i % cols;
            const std::uint32_t gy = i / cols;
            solve_node(tree, c,
                       Rect{inner.x + static_cast<float>(gx) * (cw + gap),
                            inner.y + static_cast<float>(gy) * (ch + gap), cw, ch},
                       metrics);
            ++i;
        }
        return;
    }

    const float main_len = horiz ? inner.w : inner.h;
    const float total_gap = gap * static_cast<float>(vis_count > 0 ? vis_count - 1u : 0u);
    const float remaining = std::max(0.0f, main_len - total_gap - total_fixed_main);
    float cursor = horiz ? inner.x : inner.y;
    if (node.kind == WidgetKind::Scroll) cursor -= node.scroll_y;

    for (std::uint32_t c = node.first_child; c != kInvalidNode; c = nodes[c].next_sibling) {
        if (!nodes[c].visible) continue;
        if (nodes[c].kind == WidgetKind::Modal && !nodes[c].modal_open) continue;
        float span = 0.0f;
        if (nodes[c].style.flex_grow > 0.0f && total_flex > 0.0f) {
            span = remaining * (nodes[c].style.flex_grow / total_flex);
        } else {
            const float fdim = horiz ? nodes[c].style.fixed_w : nodes[c].style.fixed_h;
            span = (fdim > 0.0f) ? fdim : (horiz ? 80.0f : 32.0f);
        }
        Rect cb = horiz ? Rect{cursor, inner.y, span, inner.h} : Rect{inner.x, cursor, inner.w, span};
        solve_node(tree, c, cb, metrics);
        cursor += span + gap;
    }
}

void WidgetRenderer::paint_node(const WidgetTree& tree,
                                std::uint32_t idx,
                                const DiagnosticBannerState* diagnostics,
                                std::size_t diagnostic_count,
                                const ResponsiveMetrics& metrics,
                                std::uint64_t anim_step) {
    const auto& nodes = tree.nodes();
    if (idx >= nodes.size() || !boxes_[idx].visible) return;
    const WidgetNode& node = nodes[idx];
    const Rect r = boxes_[idx].rect;

    const bool focused = (focused_widget_id_ == idx);
    switch (node.kind) {
    case WidgetKind::Column:
    case WidgetKind::Row:
    case WidgetKind::Stack:
    case WidgetKind::Split:
    case WidgetKind::Grid:
        break;
    case WidgetKind::Scroll:
        push_cmd(DrawCmd{DrawCmdKind::ClipPush, r, 0.0f, 0.0f, 0, 0, idx, 0, 0.0f, 0.0f, 0.0f, {}, TextAlign::Start});
        if (node.row_height > 0.0f && boxes_[idx].last_virtual_row > boxes_[idx].first_virtual_row) {
            for (std::uint32_t row = boxes_[idx].first_virtual_row; row < boxes_[idx].last_virtual_row; ++row) {
                const float ry = r.y + node.style.padding + static_cast<float>(row) * node.row_height - node.scroll_y;
                if (ry + node.row_height < r.y || ry > r.y + r.h) continue;
                push_cmd(DrawCmd{DrawCmdKind::FillRect, Rect{r.x + node.style.padding, ry, r.w - 2.0f * node.style.padding, node.row_height - 2.0f},
                                 0.0f, 0.0f, (row & 1u) ? 0x1A1E24FFu : 0x16191EFFu, 0, idx, row, 0.0f, 0.0f, 0.0f, {}, TextAlign::Start});
            }
        }
        break;
    case WidgetKind::Card:
    case WidgetKind::Section:
    case WidgetKind::Collapsible:
    case WidgetKind::Toolbar:
    case WidgetKind::Modal:
        push_cmd(DrawCmd{DrawCmdKind::RoundedRect, r, node.style.radius, node.style.border_width,
                         node.style.fill_rgba, node.style.border_rgba, idx, 0, 0.0f, 0.0f, 0.0f, node.label, node.style.text_align});
        break;
    case WidgetKind::Tabs:
    case WidgetKind::Segmented:
        push_cmd(DrawCmd{DrawCmdKind::RoundedRect, r, node.style.radius, 1.0f,
                         node.style.fill_rgba, node.style.border_rgba, idx, node.active_index, 0.0f, 0.0f, 0.0f, node.label, node.style.text_align});
        break;
    case WidgetKind::Text:
    case WidgetKind::Markdown:
    case WidgetKind::CodeDiff:
    case WidgetKind::KvList:
    case WidgetKind::DataTable:
    case WidgetKind::EmptyState:
    case WidgetKind::LogStream:
    case WidgetKind::TerminalSlot:
        push_cmd(DrawCmd{DrawCmdKind::RoundedRect, r, node.style.radius, node.style.border_width,
                         node.style.fill_rgba, focused ? node.style.accent_rgba : node.style.border_rgba,
                         idx, 0, 0.0f, 0.0f, 0.0f, {}, node.style.text_align});
        if (!node.text.empty() || !node.label.empty()) {
            push_cmd(DrawCmd{DrawCmdKind::TextRun, r, 0.0f, 0.0f, node.style.text_rgba, 0, idx, 0, 0.0f, 0.0f, 0.0f,
                             node.text.empty() ? std::string_view(node.label) : std::string_view(node.text), node.style.text_align});
        }
        break;
    case WidgetKind::Composer: {
        // R248: Suppress prompt focus ring, caret, and selection highlight whenever any menu/popup/modal is open!
        const bool prompt_active = focused && !popup_active_in_frame_;
        push_cmd(DrawCmd{DrawCmdKind::RoundedRect, r, node.style.radius, node.style.border_width,
                         node.style.fill_rgba, prompt_active ? node.style.accent_rgba : node.style.border_rgba,
                         idx, 0, 0.0f, 0.0f, 0.0f, {}, node.style.text_align});
        if (prompt_active) {
            const std::size_t tlen = node.text.size();
            const std::size_t anchor_pos = std::min(node.selection_anchor, tlen);
            const std::size_t caret_pos = std::min(node.caret_offset, tlen);
            const float char_advance = 7.5f * metrics.zoom_k;
            const float text_x0 = r.x + node.style.padding;
            const float line_y = r.y + node.style.padding;
            const float line_h = std::max(16.0f * metrics.zoom_k, r.h - 2.0f * node.style.padding);
            if (anchor_pos != caret_pos) {
                const std::size_t sel_from = std::min(anchor_pos, caret_pos);
                const std::size_t sel_to = std::max(anchor_pos, caret_pos);
                const float sel_x = std::min(r.x + r.w, text_x0 + static_cast<float>(sel_from) * char_advance);
                const float sel_w = std::max(2.0f, std::min(r.x + r.w - sel_x,
                                                            static_cast<float>(sel_to - sel_from) * char_advance));
                push_cmd(DrawCmd{DrawCmdKind::PromptSelection, Rect{sel_x, line_y, sel_w, line_h},
                                 3.0f, 0.0f, 0x5CB4EF55u, 0, idx,
                                 static_cast<std::uint32_t>(sel_from),
                                 static_cast<float>(sel_to - sel_from), 0.0f, 0.0f,
                                 std::string_view(node.text).substr(sel_from, sel_to - sel_from),
                                 TextAlign::Start});
            }
            const float caret_x = std::min(std::max(text_x0, r.x + r.w - 2.0f),
                                           text_x0 + static_cast<float>(caret_pos) * char_advance);
            push_cmd(DrawCmd{DrawCmdKind::PromptCaret, Rect{caret_x, line_y, 2.0f * metrics.zoom_k, line_h},
                             1.0f, 0.0f, node.style.text_rgba, 0, idx,
                             static_cast<std::uint32_t>(caret_pos), 0.0f, 0.0f, 0.0f, {}, TextAlign::Start});
        }
        if (!node.text.empty() || !node.label.empty()) {
            push_cmd(DrawCmd{DrawCmdKind::TextRun, r, 0.0f, 0.0f, node.style.text_rgba, 0, idx, 0, 0.0f, 0.0f, 0.0f,
                             node.text.empty() ? std::string_view(node.label) : std::string_view(node.text), node.style.text_align});
        }
        break;
    }
    case WidgetKind::Badge:
        push_cmd(DrawCmd{DrawCmdKind::BadgePill, r, node.style.radius, 0.0f, node.style.accent_rgba,
                         node.style.text_rgba, idx, 0, 0.0f, 0.0f, 0.0f, node.label, node.style.text_align});
        break;
    case WidgetKind::CursorPip:
        push_cmd(DrawCmd{DrawCmdKind::CursorCell, Rect{r.x, r.y, 17.3f * metrics.zoom_k, 28.0f * metrics.zoom_k},
                         3.36f * metrics.zoom_k, 1.0f,
                         node.cursor_look == sync::CursorLook::Pulse ? node.style.accent_rgba : 0x555555FFu,
                         static_cast<std::uint32_t>(node.cursor_look), idx, node.cursor_agents, 1.0f, 0.0f, 0.0f, {}, TextAlign::Start});
        break;
    case WidgetKind::KnightRider: {
        const float lw = 17.3f * metrics.zoom_k;
        const float lh = 28.0f * metrics.zoom_k;
        const float gap = 4.0f * metrics.zoom_k;
        auto measure_badge = [&](std::uint32_t over) noexcept -> float {
            std::uint32_t digits = 1u;
            for (std::uint32_t v = over; v >= 10u; v /= 10u) ++digits;
            const float pw = std::max(28.0f * metrics.zoom_k,
                                      static_cast<float>(1u + digits) * 9.0f * metrics.zoom_k + 12.0f * metrics.zoom_k);
            return pw + 2.0f * metrics.zoom_k;
        };
        KnightRiderLayout krl = compute_knight_rider_layout(
            node.cursor_agents, r.w, lw, gap, metrics.scanner_share_percent, 0.0f, metrics.person_bubble_max_percent);
        if (node.cursor_look == sync::CursorLook::Pulse && krl.clipped && krl.overflow_count > 0) {
            for (int pass = 0; pass < 2; ++pass) {
                const KnightRiderLayout next = compute_knight_rider_layout(
                    node.cursor_agents, r.w, lw, gap, metrics.scanner_share_percent,
                    measure_badge(krl.overflow_count), metrics.person_bubble_max_percent);
                const bool same = (next.rendered_lamps == krl.rendered_lamps && next.above == krl.above);
                krl = next;
                if (same) break;
            }
        }
        const std::uint32_t lamps = krl.rendered_lamps;
        const std::uint32_t active_lamp = static_cast<std::uint32_t>(anim_step % lamps);
        for (std::uint32_t l = 0; l < lamps; ++l) {
            const float lx = r.x + static_cast<float>(l) * (lw + gap);
            const float glow = (node.cursor_look == sync::CursorLook::Pulse) ? (l == active_lamp ? 1.0f : 0.35f) : 0.0f;
            push_cmd(DrawCmd{DrawCmdKind::KnightRiderLamp, Rect{lx, r.y, lw, lh}, 3.36f * metrics.zoom_k, 1.0f,
                             node.style.accent_rgba, static_cast<std::uint32_t>(node.cursor_look), idx, l, glow, 0.0f, 0.0f, {}, TextAlign::Start});
        }
        if (krl.clipped && krl.overflow_count > 0 && node.cursor_look == sync::CursorLook::Pulse) {
            char* popup_buf = arena_.alloc_raw_array<char>(16);
            std::string_view popup_sv;
            if (popup_buf != nullptr) {
                char rev[12]{};
                std::size_t rlen = 0;
                std::uint32_t v = krl.overflow_count;
                do {
                    rev[rlen++] = static_cast<char>('0' + (v % 10u));
                    v /= 10u;
                } while (v > 0 && rlen < sizeof(rev));
                popup_buf[0] = '+';
                for (std::size_t k = 0; k < rlen; ++k) {
                    popup_buf[1 + k] = rev[rlen - 1 - k];
                }
                popup_sv = std::string_view(popup_buf, 1u + rlen);
            }
            const float pill_w = std::max(28.0f * metrics.zoom_k,
                                          static_cast<float>(popup_sv.size()) * 9.0f * metrics.zoom_k + 12.0f * metrics.zoom_k);
            const float pill_x = r.x + krl.bar_width_pt + 6.0f * metrics.zoom_k;
            push_cmd(DrawCmd{DrawCmdKind::BadgePill, Rect{pill_x, r.y, pill_w, lh}, 6.0f * metrics.zoom_k, 0.0f,
                             0x282A2EFFu, 0xAEB5BFFFu, idx, krl.overflow_count, 0.0f, 0.0f, 0.0f, popup_sv, TextAlign::Center});
        }
        break;
    }
    case WidgetKind::Meter: {
        const float pct = std::clamp(node.meter_value, 0.0f, 1.0f);
        push_cmd(DrawCmd{DrawCmdKind::RoundedRect, r, node.style.radius, 1.0f, node.style.fill_rgba,
                         node.style.border_rgba, idx, 0, 0.0f, 0.0f, 0.0f, {}, TextAlign::Start});
        push_cmd(DrawCmd{DrawCmdKind::MeterFill, Rect{r.x, r.y, r.w * pct, r.h}, node.style.radius, 0.0f,
                         node.style.accent_rgba, 0, idx, 0, pct, 0.0f, 0.0f, {}, TextAlign::Start});
        break;
    }
    case WidgetKind::Sparkline: {
        if (node.series.size() >= 2) {
            const float dx = r.w / static_cast<float>(node.series.size() - 1);
            for (std::size_t i = 0; i + 1 < node.series.size(); ++i) {
                const float x1 = r.x + static_cast<float>(i) * dx;
                const float x2 = r.x + static_cast<float>(i + 1) * dx;
                const float y1 = r.y + r.h * (1.0f - std::clamp(node.series[i], 0.0f, 1.0f));
                const float y2 = r.y + r.h * (1.0f - std::clamp(node.series[i + 1], 0.0f, 1.0f));
                push_cmd(DrawCmd{DrawCmdKind::SparklineSegment, Rect{x1, y1, x2 - x1, y2 - y1}, 0.0f, 1.5f,
                                 node.style.accent_rgba, 0, idx, static_cast<std::uint32_t>(i), 0.0f, x2, y2, {}, TextAlign::Start});
            }
        }
        break;
    }
    case WidgetKind::Button:
    case WidgetKind::Toggle:
    case WidgetKind::Select:
    case WidgetKind::TextInput:
    case WidgetKind::SearchInput:
        push_cmd(DrawCmd{DrawCmdKind::RoundedRect, r, node.style.radius, focused ? 2.0f : node.style.border_width,
                         node.checked ? node.style.accent_rgba : node.style.fill_rgba,
                         focused ? node.style.accent_rgba : node.style.border_rgba,
                         idx, node.checked ? 1u : 0u, 0.0f, 0.0f, 0.0f, node.label, node.style.text_align});
        if (!node.text.empty() || !node.label.empty()) {
            push_cmd(DrawCmd{DrawCmdKind::TextRun, r, 0.0f, 0.0f, node.style.text_rgba, 0, idx, 0, 0.0f, 0.0f, 0.0f,
                             node.text.empty() ? std::string_view(node.label) : std::string_view(node.text), node.style.text_align});
        }
        break;
    }

    if (node.interactive || node.kind == WidgetKind::Button || node.kind == WidgetKind::Toggle ||
        node.kind == WidgetKind::Segmented || node.kind == WidgetKind::Select ||
        node.kind == WidgetKind::TextInput || node.kind == WidgetKind::SearchInput ||
        node.kind == WidgetKind::Tabs || node.kind == WidgetKind::Collapsible ||
        node.kind == WidgetKind::Composer) {
        push_hit(HitEntry{r, idx, static_cast<std::uint32_t>(hit_count_), HitRole::Widget, 0, node.action_id});
    }

    // Per-panel Starlark DiagnosticBanner: keeps last-good view rendered AND shows "last-good view kept + Send error to AI".
    if (diagnostics != nullptr) {
        for (std::size_t di = 0; di < diagnostic_count; ++di) {
            if (diagnostics[di].active && diagnostics[di].panel_widget_id == idx) {
                const float bh = 36.0f;
                const Rect banner{r.x + 4.0f, r.y + 4.0f, std::max(0.0f, r.w - 8.0f), std::min(bh, r.h)};
                const Rect send_btn{std::max(banner.x + 8.0f, banner.x + banner.w - 136.0f), banner.y + 4.0f, 128.0f, 28.0f};
                push_cmd(DrawCmd{DrawCmdKind::DiagnosticOverlay, banner, 6.0f, 1.0f, 0x831A18E0u, 0xEA3D38FFu, idx,
                                 static_cast<std::uint32_t>(di), 0.0f, 0.0f, 0.0f,
                                 diagnostics[di].summary.empty() ? std::string_view("Starlark error — last-good view kept")
                                                                 : std::string_view(diagnostics[di].summary), TextAlign::Start});
                push_cmd(DrawCmd{DrawCmdKind::BadgePill, send_btn, 5.0f, 0.0f, 0xEA3D38FFu, 0xFFFFFFFFu, idx,
                                 static_cast<std::uint32_t>(di), 0.0f, 0.0f, 0.0f, "Send error to AI", TextAlign::Center});
                push_hit(HitEntry{send_btn, idx, static_cast<std::uint32_t>(hit_count_ + 1), HitRole::DiagnosticSendToAi,
                                  static_cast<std::uint32_t>(di), "send_diagnostic_to_ai"});
            }
        }
    }

    if (!(node.kind == WidgetKind::Collapsible && !node.checked)) {
        for (std::uint32_t c = node.first_child; c != kInvalidNode; c = nodes[c].next_sibling) {
            paint_node(tree, c, diagnostics, diagnostic_count, metrics, anim_step);
        }
    }

    if (node.kind == WidgetKind::Scroll) {
        push_cmd(DrawCmd{DrawCmdKind::ClipPop, r, 0.0f, 0.0f, 0, 0, idx, 0, 0.0f, 0.0f, 0.0f, {}, TextAlign::Start});
    }
}

RenderedFrame WidgetRenderer::render_frame(const WidgetTree& tree,
                                           const DiagnosticBannerState* diagnostics,
                                           std::size_t diagnostic_count,
                                           const ClientLock& lock,
                                           const ResponsiveMetrics& metrics,
                                           std::uint64_t anim_step) {
    arena_.reset();
    last_vp_w_ = std::max(1.0f, metrics.viewport_w);
    last_vp_h_ = std::max(1.0f, metrics.viewport_h);

    const std::size_t n = tree.nodes().size();
    node_count_ = n;
    cmd_cap_ = std::clamp<std::size_t>(n * 8u + 64u, 256u, kMaxDrawCmds);
    hit_cap_ = std::clamp<std::size_t>(n * 2u + 16u, 64u, kMaxHits);
    link_cap_ = std::clamp<std::size_t>(hit_cap_ * 4u, 256u, kMaxGridLinks);
    focus_cap_ = std::max<std::size_t>(64u, n);
    boxes_ = n > 0 ? arena_.alloc_array<LayoutBox>(n) : nullptr;
    cmds_ = arena_.alloc_raw_array<DrawCmd>(cmd_cap_);
    hits_ = arena_.alloc_raw_array<HitEntry>(hit_cap_);
    grid_heads_ = arena_.alloc_raw_array<std::uint32_t>(kGridDim * kGridDim);
    link_hit_idx_ = arena_.alloc_raw_array<std::uint32_t>(link_cap_);
    link_next_ = arena_.alloc_raw_array<std::uint32_t>(link_cap_);
    focus_ids_ = arena_.alloc_raw_array<std::uint32_t>(focus_cap_);

    cmd_count_ = 0;
    hit_count_ = 0;
    link_count_ = 0;
    focus_count_ = 0;

    if (grid_heads_ != nullptr) {
        std::fill(grid_heads_, grid_heads_ + (kGridDim * kGridDim), kInvalidNode);
    }

    RenderedFrame out;

    // Desktop Client Lock invariant: when !draws_content(), IMMEDIATELY blank all transcript/surface content!
    if (!lock.draws_content()) {
        const Rect full{0.0f, 0.0f, last_vp_w_, last_vp_h_};
        push_cmd(DrawCmd{DrawCmdKind::LockScreenOverlay, full, 0.0f, 0.0f, 0x0C0F13FFu, 0x282A2EFFu,
                         kInvalidNode, static_cast<std::uint32_t>(lock.reason()), 0.0f, 0.0f, 0.0f, "Nexus Locked", TextAlign::Center});
        const Rect unlock_rect{0.5f * (last_vp_w_ - 220.0f), 0.5f * (last_vp_h_ - 44.0f), 220.0f, 44.0f};
        push_hit(HitEntry{unlock_rect, kInvalidNode, 0, HitRole::LockUnlockPrompt, 0, "prompt_unlock"});

        out.locked = true;
        out.content_blanked = true;
        out.node_count = 0;
        out.boxes = nullptr;
        out.cmd_count = cmd_count_;
        out.cmds = cmds_;
        out.hit_count = hit_count_;
        out.hits = hits_;
        out.focus_count = 0;
        out.focus_ids = nullptr;
        out.focused_widget_id = kInvalidNode;
        out.arena_used_bytes = arena_.used_bytes();
        out.arena_overflow = arena_.overflowed();
        return out;
    }

    popup_active_in_frame_ = has_open_menu_or_popup(tree);

    if (n > 0 && boxes_ != nullptr) {
        const Rect content_bounds{
            metrics.content_left,
            metrics.content_top,
            std::max(1.0f, metrics.content_right - metrics.content_left),
            std::max(1.0f, metrics.content_bottom - metrics.content_top),
        };
        solve_node(tree, 0, content_bounds, metrics);

        if (popup_active_in_frame_) {
            if (focused_widget_id_ < n && tree.nodes()[focused_widget_id_].kind == WidgetKind::Composer) {
                pre_popup_focus_id_ = focused_widget_id_;
                focused_widget_id_ = kInvalidNode;
            }
        } else {
            if (pre_popup_focus_id_ < n && boxes_[pre_popup_focus_id_].visible &&
                (focused_widget_id_ == kInvalidNode || focused_widget_id_ >= n || !boxes_[focused_widget_id_].visible)) {
                focused_widget_id_ = pre_popup_focus_id_;
                pre_popup_focus_id_ = kInvalidNode;
            } else if (metrics.focus_prompt_each_frame && prompt_widget_id_ < n && boxes_[prompt_widget_id_].visible &&
                       (focused_widget_id_ == kInvalidNode || focused_widget_id_ == prompt_widget_id_)) {
                focused_widget_id_ = prompt_widget_id_;
                pre_popup_focus_id_ = kInvalidNode;
            }
        }

        paint_node(tree, 0, diagnostics, diagnostic_count, metrics, anim_step);
    }

    out.locked = false;
    out.content_blanked = false;
    out.node_count = n;
    out.boxes = boxes_;
    out.cmd_count = cmd_count_;
    out.cmds = cmds_;
    out.hit_count = hit_count_;
    out.hits = hits_;
    out.focus_count = focus_count_;
    out.focus_ids = focus_ids_;
    out.focused_widget_id = focused_widget_id_;
    out.arena_used_bytes = arena_.used_bytes();
    out.arena_overflow = arena_.overflowed();
    return out;
}

const HitEntry* WidgetRenderer::hit_test(float px, float py) const noexcept {
    if (hits_ == nullptr || hit_count_ == 0 || grid_heads_ == nullptr || link_hit_idx_ == nullptr || link_next_ == nullptr) {
        return nullptr;
    }
    if (px < 0.0f || py < 0.0f || px >= last_vp_w_ || py >= last_vp_h_) return nullptr;
    const float cell_w = std::max(1.0f, last_vp_w_ / static_cast<float>(kGridDim));
    const float cell_h = std::max(1.0f, last_vp_h_ / static_cast<float>(kGridDim));
    const std::size_t gx = static_cast<std::size_t>(std::clamp(static_cast<int>(px / cell_w), 0, static_cast<int>(kGridDim - 1)));
    const std::size_t gy = static_cast<std::size_t>(std::clamp(static_cast<int>(py / cell_h), 0, static_cast<int>(kGridDim - 1)));

    const HitEntry* best = nullptr;
    std::uint32_t link = grid_heads_[gy * kGridDim + gx];
    while (link != kInvalidNode) {
        const HitEntry& cand = hits_[link_hit_idx_[link]];
        if (cand.rect.contains(px, py)) {
            if (best == nullptr || cand.z_order >= best->z_order) {
                best = &cand;
            }
        }
        link = link_next_[link];
    }
    return best;
}

UiAction WidgetRenderer::handle_pointer_click(float px, float py, const ClientLock& lock) {
    if (!lock.draws_content()) {
        return UiAction{UiActionKind::PromptUnlock, kInvalidNode, "prompt_unlock", 0};
    }
    const HitEntry* hit = hit_test(px, py);
    if (hit == nullptr) return UiAction{};
    if (hit->role == HitRole::DiagnosticSendToAi) {
        return UiAction{UiActionKind::SendDiagnosticToAi, hit->widget_id, hit->action_id, hit->diag_index};
    }
    if (hit->role == HitRole::LockUnlockPrompt) {
        return UiAction{UiActionKind::PromptUnlock, kInvalidNode, hit->action_id, 0};
    }
    focused_widget_id_ = hit->widget_id;
    return UiAction{UiActionKind::ActivateWidget, hit->widget_id, hit->action_id, 0};
}

namespace {

bool shift_matches(ShiftMatch rule, bool shift_held) noexcept {
    switch (rule) {
        case ShiftMatch::Ignore: return true;
        case ShiftMatch::RequireFalse: return !shift_held;
        case ShiftMatch::RequireTrue: return shift_held;
    }
    return false;
}

bool shift_rules_overlap(ShiftMatch a, ShiftMatch b) noexcept {
    if (a == ShiftMatch::Ignore || b == ShiftMatch::Ignore) return true;
    return a == b;
}

bool ieq_ascii(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

bool parse_chord_spec(std::string_view chord, KeyCode& out_key, bool& out_primary, ShiftMatch& out_shift) noexcept {
    out_key = KeyCode::None;
    out_primary = false;
    out_shift = ShiftMatch::Ignore;
    bool saw_shift = false;
    std::size_t pos = 0;
    while (pos < chord.size()) {
        std::size_t next = chord.find('+', pos);
        std::string_view tok = (next == std::string_view::npos) ? chord.substr(pos) : chord.substr(pos, next - pos);
        while (!tok.empty() && (tok.front() == ' ' || tok.front() == '	')) tok.remove_prefix(1);
        while (!tok.empty() && (tok.back() == ' ' || tok.back() == '	')) tok.remove_suffix(1);
        if (!tok.empty()) {
            if (ieq_ascii(tok, "Command") || ieq_ascii(tok, "Cmd") || ieq_ascii(tok, "Ctrl") ||
                ieq_ascii(tok, "Control") || ieq_ascii(tok, "Alt") || ieq_ascii(tok, "Meta")) {
                out_primary = true;
            } else if (ieq_ascii(tok, "Shift")) {
                saw_shift = true;
            } else if (ieq_ascii(tok, "K")) {
                out_key = KeyCode::CharK;
            } else if (ieq_ascii(tok, "T")) {
                out_key = KeyCode::CharT;
            } else if (ieq_ascii(tok, "W")) {
                out_key = KeyCode::CharW;
            } else if (ieq_ascii(tok, "F")) {
                out_key = KeyCode::CharF;
            } else if (ieq_ascii(tok, "H")) {
                out_key = KeyCode::CharH;
            } else if (ieq_ascii(tok, "Escape") || ieq_ascii(tok, "Esc")) {
                out_key = KeyCode::Escape;
            } else if (ieq_ascii(tok, "Enter") || ieq_ascii(tok, "Return")) {
                out_key = KeyCode::Enter;
            } else if (ieq_ascii(tok, "Space")) {
                out_key = KeyCode::Space;
            } else if (ieq_ascii(tok, "Tab")) {
                out_key = KeyCode::Tab;
            } else if (ieq_ascii(tok, "Backspace")) {
                out_key = KeyCode::Backspace;
            } else {
                return false;
            }
        }
        if (next == std::string_view::npos) break;
        pos = next + 1;
    }
    if (out_key == KeyCode::None) return false;
    if (saw_shift) {
        out_shift = ShiftMatch::RequireTrue;
    } else if (out_key == KeyCode::CharK || out_key == KeyCode::CharW ||
               out_key == KeyCode::CharF || out_key == KeyCode::CharH ||
               out_key == KeyCode::Escape) {
        // Keep v2 Shift-agnostic behaviour for K/W/F/H/Escape when loaded from config.json.
        out_shift = ShiftMatch::Ignore;
    } else {
        out_shift = ShiftMatch::RequireFalse;
    }
    return true;
}

bool extract_json_object_body(std::string_view json, std::string_view key, std::string_view& out_body) noexcept {
    std::string needle = "\"";
    needle.append(key.data(), key.size());
    needle.push_back('"');
    const std::size_t kp = json.find(needle);
    if (kp == std::string_view::npos) return false;
    std::size_t colon = json.find(':', kp + needle.size());
    if (colon == std::string_view::npos) return false;
    std::size_t open = json.find('{', colon + 1);
    if (open == std::string_view::npos) return false;
    int depth = 0;
    bool in_str = false;
    for (std::size_t i = open; i < json.size(); ++i) {
        const char c = json[i];
        if (in_str) {
            if (c == '\\' && i + 1 < json.size()) { ++i; continue; }
            if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') { in_str = true; continue; }
        if (c == '{') ++depth;
        else if (c == '}') {
            --depth;
            if (depth == 0) {
                out_body = json.substr(open + 1, i - open - 1);
                return true;
            }
        }
    }
    return false;
}

bool next_json_str_pair(std::string_view body, std::size_t& pos, std::string_view& k, std::string_view& v) noexcept {
    auto read_str = [&](std::string_view& out) -> bool {
        while (pos < body.size() && body[pos] != '"') ++pos;
        if (pos >= body.size()) return false;
        const std::size_t start = ++pos;
        while (pos < body.size() && body[pos] != '"') {
            if (body[pos] == '\\' && pos + 1 < body.size()) { pos += 2; continue; }
            ++pos;
        }
        if (pos >= body.size()) return false;
        out = body.substr(start, pos - start);
        ++pos;
        return true;
    };
    if (!read_str(k)) return false;
    while (pos < body.size() && body[pos] != ':') ++pos;
    if (pos >= body.size()) return false;
    ++pos;
    return read_str(v);
}

std::string_view canonical_window_action(std::string_view raw) noexcept {
    if (raw == "open_terminal") return "new_terminal";
    if (raw == "dismiss") return "dismiss_modal";
    if (raw == "toggle_hide" || raw == "view.toggle_hide") return "hide_mode";
    return raw;
}

}  // namespace

namespace {

bool is_routed_widget_action(std::string_view canon) noexcept {
    return canon == "quick_switcher" || canon == "undo_close_tab" || canon == "new_terminal" ||
           canon == "close_tab" || canon == "find" || canon == "hide_mode" ||
           canon == "dismiss_modal" || canon == "stop";
}

}  // namespace

KeyBindingTable::KeyBindingTable() noexcept
    : entries_{
          KeyBindingEntry{KeyCode::None, false, ShiftMatch::Ignore, false, UiActionKind::ShortcutQuickSwitcher, "quick_switcher"},
          KeyBindingEntry{KeyCode::None, false, ShiftMatch::RequireTrue, false, UiActionKind::ShortcutUndoCloseTab, "undo_close_tab"},
          KeyBindingEntry{KeyCode::None, false, ShiftMatch::RequireFalse, false, UiActionKind::ShortcutNewTerminal, "new_terminal"},
          KeyBindingEntry{KeyCode::None, false, ShiftMatch::Ignore, false, UiActionKind::ShortcutCloseTab, "close_tab"},
          KeyBindingEntry{KeyCode::None, false, ShiftMatch::Ignore, false, UiActionKind::ShortcutFind, "find"},
          // Locked entries: Command+H (hide_mode), Escape (dismiss_modal), Command+Escape (owner stop).
          KeyBindingEntry{KeyCode::CharH, true, ShiftMatch::Ignore, true, UiActionKind::ShortcutToggleHideMode, "hide_mode"},
          KeyBindingEntry{KeyCode::Escape, false, ShiftMatch::Ignore, true, UiActionKind::DismissModal, "dismiss_modal"},
          KeyBindingEntry{KeyCode::Escape, true, ShiftMatch::Ignore, true, UiActionKind::None, "stop"},
      } {
    // Load build-time generated fallback straight from game/views/bindings.star (zero hand-typed C++ copy).
    (void)reload_config_json(kGeneratedBindingsFallbackJson);
}

void KeyBindingTable::clear_unlocked() noexcept {
    for (KeyBindingEntry& e : entries_) {
        if (e.locked) continue;
        e.key = KeyCode::None;
        e.primary_mod = false;
        e.shift = ShiftMatch::Ignore;
    }
}

bool KeyBindingTable::collides_with_locked(KeyCode key, bool primary_mod, ShiftMatch shift) const noexcept {
    for (const KeyBindingEntry& e : entries_) {
        if (!e.locked) continue;
        if (e.key == key && e.primary_mod == primary_mod && shift_rules_overlap(e.shift, shift)) {
            return true;
        }
    }
    return false;
}

bool KeyBindingTable::override_binding(std::string_view action_id, KeyCode key, bool primary_mod, ShiftMatch shift) noexcept {
    const std::string_view canon = canonical_window_action(action_id);
    if (collides_with_locked(key, primary_mod, shift)) {
        return false;
    }
    KeyBindingEntry* target = nullptr;
    for (KeyBindingEntry& e : entries_) {
        if (canon == e.action_id) {
            if (e.locked) return false;
            target = &e;
            break;
        }
    }
    if (target == nullptr) return false;
    // Clear any other unlocked entry that previously owned this exact chord so the override wins cleanly.
    for (KeyBindingEntry& other : entries_) {
        if (&other == target || other.locked) continue;
        if (other.key == key && other.primary_mod == primary_mod && shift_rules_overlap(other.shift, shift)) {
            other.key = KeyCode::None;
        }
    }
    target->key = key;
    target->primary_mod = primary_mod;
    target->shift = shift;
    return true;
}

bool KeyBindingTable::apply_config_json(std::string_view config_json) noexcept {
    KeyBindingTable staged = *this;
    bool all_ok = true;
    std::string_view body;
    if (extract_json_object_body(config_json, "hide_mode_keys", body)) {
        // hide_mode_keys is locked; any non-empty override is refused.
        std::size_t pos = 0;
        std::string_view k, v;
        if (next_json_str_pair(body, pos, k, v)) all_ok = false;
    }
    if (extract_json_object_body(config_json, "window_keys", body)) {
        std::size_t pos = 0;
        std::string_view chord, act;
        while (next_json_str_pair(body, pos, chord, act)) {
            const std::string_view canon = canonical_window_action(act);
            if (!is_routed_widget_action(canon)) {
                // Ignore actions not routed by WidgetRenderer (tab_1..tab_10, zoom_in/out, etc.).
                continue;
            }
            KeyCode kc = KeyCode::None;
            bool prim = false;
            ShiftMatch sm = ShiftMatch::Ignore;
            if (!parse_chord_spec(chord, kc, prim, sm)) {
                all_ok = false;
                continue;
            }
            if (canon == "stop") {
                if (!(kc == KeyCode::Escape && prim)) all_ok = false;
                continue;
            }
            if (!staged.override_binding(canon, kc, prim, sm)) all_ok = false;
        }
    }
    if (extract_json_object_body(config_json, "ui_keys", body)) {
        std::size_t pos = 0;
        std::string_view act, chord;
        while (next_json_str_pair(body, pos, act, chord)) {
            const std::string_view canon = canonical_window_action(act);
            if (canon == "dismiss_modal") {
                if (!ieq_ascii(chord, "Escape")) all_ok = false;
                continue;
            }
            if (!is_routed_widget_action(canon)) {
                // Ignore actions not routed by WidgetRenderer (submit, queue, paste, copy, cut, etc.).
                continue;
            }
            KeyCode kc = KeyCode::None;
            bool prim = false;
            ShiftMatch sm = ShiftMatch::Ignore;
            if (!parse_chord_spec(chord, kc, prim, sm)) {
                all_ok = false;
                continue;
            }
            if (!staged.override_binding(canon, kc, prim, sm)) all_ok = false;
        }
    }
    if (!all_ok) {
        return false;
    }
    *this = staged;
    return true;
}

bool KeyBindingTable::reload_config_json(std::string_view config_json) noexcept {
    std::string_view body;
    const bool has_win = extract_json_object_body(config_json, "window_keys", body);
    const bool has_ui = extract_json_object_body(config_json, "ui_keys", body);
    if (!has_win && !has_ui) {
        return false;
    }
    KeyBindingTable staged = *this;
    staged.clear_unlocked();
    if (!staged.apply_config_json(config_json)) {
        return false;
    }
    *this = staged;
    return true;
}

bool KeyBindingTable::match_shortcut(const KeyEvent& ev, UiAction& out) const noexcept {
    if (ev.key == KeyCode::None) return false;
    const bool cmd = ev.mac_mode ? ev.super_or_cmd : (ev.ctrl || ev.alt);
    for (const KeyBindingEntry& e : entries_) {
        if (e.kind == UiActionKind::DismissModal || e.kind == UiActionKind::None || e.key == KeyCode::None) continue;
        if (e.key == ev.key && e.primary_mod == cmd && shift_matches(e.shift, ev.shift)) {
            out = UiAction{e.kind, kInvalidNode, e.action_id, 0};
            return true;
        }
    }
    return false;
}

bool KeyBindingTable::matches_dismiss(const KeyEvent& ev) const noexcept {
    if (ev.key == KeyCode::None) return false;
    for (const KeyBindingEntry& e : entries_) {
        if (e.kind == UiActionKind::DismissModal && e.key != KeyCode::None) {
            return e.key == ev.key;
        }
    }
    return false;
}

UiAction WidgetRenderer::route_key(const KeyEvent& ev,
                                   const WidgetTree& tree,
                                   const ClientLock& lock,
                                   const ResponsiveMetrics& metrics) {
    if (!lock.draws_content()) {
        return UiAction{UiActionKind::BlockedWhileLocked, kInvalidNode, {}, 0};
    }
    UiAction bound_action{};
    if (key_bindings_.match_shortcut(ev, bound_action)) {
        return bound_action;
    }

    const bool popup_active = has_open_menu_or_popup(tree);
    if (key_bindings_.matches_dismiss(ev) && popup_active) {
        active_modal_id_ = kInvalidNode;
        active_menu_open_ = false;
        if (pre_popup_focus_id_ < tree.nodes().size()) {
            focused_widget_id_ = pre_popup_focus_id_;
            pre_popup_focus_id_ = kInvalidNode;
        } else if (prompt_widget_id_ < tree.nodes().size()) {
            focused_widget_id_ = prompt_widget_id_;
        }
        return UiAction{UiActionKind::DismissModal, kInvalidNode, "dismiss_modal", 0};
    }

    if (ev.key == KeyCode::Tab && focus_count_ > 0 && focus_ids_ != nullptr) {
        std::size_t pos = focus_count_;
        for (std::size_t i = 0; i < focus_count_; ++i) {
            if (focus_ids_[i] == focused_widget_id_) {
                pos = i;
                break;
            }
        }
        std::size_t next = 0;
        if (pos == focus_count_) {
            next = ev.shift ? (focus_count_ - 1) : 0;
        } else if (ev.shift) {
            next = (pos == 0) ? (focus_count_ - 1) : (pos - 1);
        } else {
            next = (pos + 1) % focus_count_;
        }
        focused_widget_id_ = focus_ids_[next];
        (void)metrics;
        return UiAction{UiActionKind::FocusChanged, focused_widget_id_, {}, 0};
    }

    if ((ev.key == KeyCode::Enter || ev.key == KeyCode::Space) && focused_widget_id_ < tree.nodes().size()) {
        const WidgetNode& n = tree.nodes()[focused_widget_id_];
        if (popup_active && n.kind == WidgetKind::Composer) {
            return UiAction{};
        }
        if (n.interactive || n.kind == WidgetKind::Button || n.kind == WidgetKind::Toggle) {
            return UiAction{UiActionKind::ActivateWidget, focused_widget_id_, n.action_id, 0};
        }
    }
    return UiAction{};
}

}  // namespace nexus::app::window
