#include "widget_renderer.h"
#include "prompt_lines.h"
#include "grapheme.h"
#include "transcript.h"
#include "draft_edit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <new>

namespace nexus::app::window {

namespace {

constexpr std::size_t kHeldCommandBudget = 1024;
constexpr std::uint32_t kCaretInk = 0xFF801FFFu;

// A single scanner lamp and the prompt use opposite halves of one 1.5s cycle.
// The fallback rasterizer takes straight-alpha ink and has no HDR glow pass.
float lamp_gain(std::uint64_t step, bool opposite) noexcept {
    const auto phase = (step % 90 + (opposite ? 45 : 0)) % 90;
    return 0.56f - 0.44f * std::cos(6.28318530718f * static_cast<float>(phase) / 90.0f);
}

Rect composer_caret(Rect line, float insertion_x, float zoom, bool at_end) noexcept {
    const float height = std::min(line.h, 28.0f * zoom);
    const float desired_width = at_end ? height * 0.618034f : std::max(2.0f, 2.5f * zoom);
    const float width = std::min(line.w, desired_width);
    const float x = at_end ? insertion_x : insertion_x - width * 0.5f;
    const float y = line.y + (line.h - height) * 0.5f + 2.0f * zoom;
    return {std::clamp(x, line.x, line.x + (line.w - width)),
            std::clamp(y, line.y, line.y + (line.h - height)), width, height};
}

} // namespace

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

// Held text never enters transcript history, selection, search or sync. Keep the
// visible suffix as views into the node so the frame owns no additional strings.
void WidgetRenderer::paint_held(const WidgetNode& node, std::uint32_t idx, Rect& content,
                                const ResponsiveMetrics& metrics, std::uint64_t anim_step) {
    constexpr float cell = SessionTranscript::kViewportCellWidth;
    constexpr float line = SessionTranscript::kViewportLineHeight;
    const float zoom = std::max(0.25f, metrics.zoom_k);
    const float width = content.w * std::clamp(metrics.person_bubble_max_percent, 1.0f, 100.0f) / 100.0f;
    if (width < cell || content.h < line) return;
    // Compact padding before wrapping short messages on narrow desktop panels.
    const float px = std::min({29.96f * zoom, width * 0.16f,
                               std::max(6.0f * zoom, (width - 14 * cell) * 0.5f)});
    const float py = std::min(21.0f * zoom, (content.h - line) * 0.25f);
    const auto columns = std::max<std::size_t>(1, static_cast<std::size_t>((width - 2 * px) / cell));
    std::array<std::string_view, 64> rows{};
    const auto room = std::clamp<std::size_t>(static_cast<std::size_t>((content.h - 2 * py) / line), 1, rows.size());
    const bool caption = room > 1 && columns >= 6;
    const auto capacity = room - (caption ? 1 : 0);
    const std::string_view text = node.held_preview;
    std::size_t count = 0, widest = caption ? 6 : 1;
    for (std::size_t start = 0;;) {
        std::size_t end = start, split = start, cells = 0, split_cells = 0;
        while (end < text.size() && cells < columns && text[end] != '\r' && text[end] != '\n') {
            const bool space = text[end] == ' ';
            end = prompt_cell_end(text, end);
            if (space) { split = end; split_cells = cells + 1; }
            ++cells;
        }
        const bool hard = end < text.size() && (text[end] == '\r' || text[end] == '\n');
        if (!hard && end < text.size() && split > start && text[end] != ' ') {
            end = split;
            cells = split_cells;
        }
        widest = std::max(widest, cells);
        rows[count++ % capacity] = text.substr(start, end - start);
        if (end == text.size()) break;
        start = hard ? prompt_cell_end(text, end) : end;
    }
    const auto visible = std::min(count, capacity);
    const float w = std::min(width, widest * cell + 2 * px);
    const float h = (visible + (caption ? 1 : 0)) * line + 2 * py;
    content.h = std::max(0.0f, content.h - h);
    const Rect box{content.x + content.w - w, content.y + content.h, w, h};
    const float radius = std::min(25.2f * zoom, 0.5f * std::min(w, h));
    push_cmd(DrawCmd{DrawCmdKind::RoundedRect, box, radius, 0, 0x252525FFu, 0, idx, 0, 0, 0, 0, {}, TextAlign::Start});

    // The engine clock advances at 60 Hz independent of presentation rate.
    const auto tick = prompt_motion_ ? anim_step : 0;
    constexpr float tau = 6.28318530718f;
    const float gain = 0.95f + 0.05f * std::cos(tau * static_cast<float>(tick % 168) / 168.0f);
    const auto channel = [&](unsigned shift) {
        return static_cast<std::uint32_t>(std::lround(((node.style.text_rgba >> shift) & 255u) * gain)) << shift;
    };
    const auto ink = channel(24) | channel(16) | channel(8) | (node.style.text_rgba & 255u);
    Rect row{box.x + px, box.y + py, w - 2 * px, line};
    const auto emit = [&](std::string_view value, std::uint32_t color) {
        if (!value.empty()) push_cmd(DrawCmd{DrawCmdKind::PromptText, row, 0, 0, color, 0, idx, 0, cell,
                                             0, 0, value, TextAlign::Start});
        row.y += line;
    };
    if (caption) emit(count > visible ? "Held.." : "Held", kCaretInk);
    for (auto i = count - visible; i < count; ++i) emit(rows[i % capacity], ink);

    const auto dash = compute_pending_dash_pattern(w, h, 3 * zoom, radius, 3, 2,
                                                   static_cast<unsigned>((tick % 120) * 64 / 120));
    if (!dash.dashed) return;
    // Traverse clockwise from the top-left tangent. Draw a single rectangle
    // per straight dash, sampling the curved parts at sub-stroke intervals.
    float distance = 0;
    std::size_t budget = kHeldCommandBudget - rows.size() - 2;
    for (int side = 0; side < 4; ++side) {
        const float along = side % 2 ? h : w;
        const float straight = std::max(0.0f, along - 2 * radius);
        const float arc = dash.radius * tau / 4;
        const auto stamp = [&](float x, float y, float length) {
            Rect b{x, y, length, dash.width};
            if (side == 1) b = {w - y - dash.width, x, dash.width, length};
            if (side == 2) b = {w - x - length, h - y - dash.width, length, dash.width};
            if (side == 3) b = {y, h - x - length, dash.width, length};
            b.x += box.x;
            b.y += box.y;
            push_cmd(DrawCmd{DrawCmdKind::FillRect, b, 0, 0, kCaretInk, 0, idx, 0, 0, 0, 0, {}, TextAlign::Start});
            --budget;
        };
        const float phase = distance + dash.dash_offset;
        for (float at = std::floor(phase / dash.period) * dash.period - phase;
             at < straight && budget; at += dash.period) {
            const float first = std::max(0.0f, at);
            const float last = std::min(straight, at + dash.dash);
            if (last > first) stamp(radius + first, 0, last - first);
        }
        distance += straight;
        const int steps = std::max(1, static_cast<int>(std::ceil(arc / (dash.width * 0.35f))));
        for (int i = 0; i < steps && budget; ++i) {
            const float t = (i + 0.5f) / steps;
            const float p = (distance + arc * t + dash.dash_offset) / dash.period;
            if ((p - std::floor(p)) * dash.period >= dash.dash) continue;
            const float a = t * tau / 4;
            stamp(along - radius - dash.inset + dash.radius * std::sin(a),
                  dash.radius * (1 - std::cos(a)), dash.width);
        }
        distance += arc;
    }
}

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

std::optional<Rect> WidgetRenderer::transcript_viewport_at(
    const WidgetTree& tree, float x, float y, std::uint32_t* widget) const noexcept {
    if (boxes_ == nullptr || node_count_ != tree.nodes().size()) return std::nullopt;
    for (std::size_t i = node_count_; i-- > 0;) {
        const auto& node = tree.nodes()[i];
        if (!boxes_[i].visible || !node.transcript || node.kind != WidgetKind::Scroll) continue;
        const Rect content = boxes_[i].transcript_content;
        if (!content.contains(x, y)) continue;
        bool clipped = false;
        for (auto parent = node.parent; parent != kInvalidNode; parent = tree.nodes()[parent].parent) {
            if (tree.nodes()[parent].kind == WidgetKind::Scroll && !boxes_[parent].rect.contains(x, y)) {
                clipped = true;
                break;
            }
        }
        if (!clipped) {
            if (widget) *widget = static_cast<std::uint32_t>(i);
            return content;
        }
    }
    return std::nullopt;
}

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

void WidgetRenderer::paint_transcript(const WidgetNode& node, std::uint32_t idx, Rect r,
                                      const ResponsiveMetrics& metrics, std::uint64_t anim_step) {
    const float pad = node.style.padding;
    Rect content{r.x + pad, r.y + pad, std::max(0.0f, r.w - 2.0f * pad), std::max(0.0f, r.h - 2.0f * pad)};
    auto& transcript = *node.transcript;
    auto* bar = node.transcript_find;
    const float line_h = SessionTranscript::kViewportLineHeight;
    const float cell = SessionTranscript::kViewportCellWidth;
    const auto fill = [&](Rect b, std::uint32_t rgba) {
        push_cmd(DrawCmd{DrawCmdKind::FillRect, b, 0, 0, rgba, 0, idx, 0, 0, 0, 0, {}, TextAlign::Start});
    };
    const auto label = [&](Rect b, std::string_view text, float cell_width = 0, bool heading = false) {
        const auto color = heading ? node.style.accent_rgba : node.style.text_rgba;
        push_cmd(DrawCmd{cell_width > 0 ? DrawCmdKind::TranscriptLine : DrawCmdKind::TextRun, b, 0, 0, color, 0, idx, 0, cell_width,
                         0, 0, text, TextAlign::Start});
    };
    const auto bytes_to_cells = [](std::string_view text) {
        return std::count_if(text.begin(), text.end(), [](unsigned char c) { return (c & 0xc0u) != 0x80u; });
    };
    Rect field{};
    if (bar != nullptr) {
        field = {content.x, content.y, content.w * 0.4f, std::min(line_h, content.h)};
        const float width = std::min(24.0f, content.w * 0.1f);
        const Rect next{content.x + content.w - width, content.y, width, field.h};
        const Rect previous{next.x - width, content.y, width, field.h};
        for (const auto& entry : {std::pair{field, "transcript_find_field"}, std::pair{previous, "transcript_find_previous"},
                                  std::pair{next, "transcript_find_next"}}) {
            fill(entry.first, node.style.fill_rgba);
            push_hit(HitEntry{entry.first, idx, static_cast<std::uint32_t>(hit_count_), HitRole::Widget, 0, entry.second});
        }
        label(previous, "<");
        label(next, ">");
        content.y += field.h;
        content.h -= field.h;
    }
    if (!node.held_preview.empty()) paint_held(node, idx, content, metrics, anim_step);
    boxes_[idx].transcript_content = content;
    auto viewport = transcript.viewport(*node.transcript_hide_mode, content.w, content.h);
    std::optional<::nexus::window::TranscriptSearchHit> current;
    if (bar != nullptr) {
        bar->search.refresh(transcript.viewport_entry_count(), [&](std::size_t i) {
            const auto [id, value] = transcript.viewport_entry(i);
            return ::nexus::window::TranscriptSearchEntry{id, value};
        }, transcript.viewport_revision());
        current = bar->search.current();
        if (current != bar->revealed && current && content.h > 0) {
            transcript.reveal_viewport_match(current->entry_id, current->offset, viewport, content.h);
            viewport = transcript.viewport(*node.transcript_hide_mode, content.w, content.h);
            bar->revealed = current;
        }
        const auto& query = bar->search.query();
        const auto caret_cells = bytes_to_cells(std::string_view(query).substr(0, bar->caret));
        const auto field_cells = static_cast<std::ptrdiff_t>(std::max(0.0f, (field.w - 4.0f) / cell));
        const auto first_cell = std::max<std::ptrdiff_t>(0, caret_cells - field_cells);
        std::size_t first_byte = 0;
        for (std::ptrdiff_t i = 0; i < first_cell; ++i) {
            first_byte = draft_edit::next_boundary(query, first_byte);
        }
        push_cmd(DrawCmd{DrawCmdKind::ClipPush, field, 0, 0, 0, 0, idx, 0, 0, 0, 0, {}, TextAlign::Start});
        if (bar->focused && field.h > 2) {
            const auto anchor_cells = bytes_to_cells(std::string_view(query).substr(0, bar->selection_anchor));
            const auto [lo, hi] = std::minmax(caret_cells, anchor_cells);
            const float left = static_cast<float>(std::max(lo, first_cell) - first_cell) * cell;
            const float right = static_cast<float>(hi - first_cell) * cell;
            fill(Rect{field.x + left, field.y + 1,
                      std::max(0.0f, std::min(field.w - left, std::max(1.0f, right - left))), field.h - 2},
                 caret_cells == anchor_cells ? node.style.text_rgba : node.style.accent_rgba);
        }
        label(field, std::string_view(query).substr(first_byte), cell);
        push_cmd(DrawCmd{DrawCmdKind::ClipPop, field, 0, 0, 0, 0, idx, 0, 0, 0, 0, {}, TextAlign::Start});
        const auto total = bar->search.hits().size();
        if (query.empty()) bar->count_text.clear();
        else if (total == 0) bar->count_text = bar->search.pending() ? "Searching..." : "No matches";
        else bar->count_text = std::to_string(bar->search.current_number()) + " of " + std::to_string(total) +
                               (bar->search.capped() ? "+" : "") + (bar->search.pending() ? "..." : "");
        label(Rect{field.x + field.w + 8, field.y, content.w * 0.4f - 8, field.h}, bar->count_text);
    }
    push_cmd(DrawCmd{DrawCmdKind::ClipPush, content, 0, 0, 0, 0, idx, 0, 0, 0, 0, {}, TextAlign::Start});
    for (std::size_t line = viewport.first_line; line < viewport.end_line; ++line) {
        const float y = content.y + (transcript.viewport_line_top(line) - viewport.scroll_y);
        const auto [poster_w, poster_h] = transcript.viewport_poster_size(line);
        if (poster_h > 0.0f) {
            const float poster_y = y + line_h;
            const float top = std::max(poster_y, content.y);
            const float bottom = std::min(poster_y + poster_h, content.y + content.h);
            if (top < bottom) {
                const Rect poster{content.x, top, poster_w, bottom - top};
                const float radius = top == poster_y && bottom == poster_y + poster_h ?
                        std::clamp(node.style.radius, 0.0f, std::min(poster_w, poster_h) * 0.25f) : 0.0f;
                push_cmd(DrawCmd{DrawCmdKind::RoundedRect, poster, radius, 0.0f,
                                 node.style.fill_rgba, 0, idx, 0, 0, 0, 0, {}, TextAlign::Start});
            }
        }
        if (y + line_h <= content.y) continue;
        const auto text = transcript.viewport_line(line);
        const auto kind = transcript.viewport_line_kind(line);
        if (kind == TranscriptBlockKind::ThematicBreak) {
            // Centre a hairline in a single row inside the content clip.
            const float stroke = node.style.border_width > 0 ? std::min(line_h, node.style.border_width) : 1.0f;
            const float at = y + (line_h - stroke) * 0.5f;
            const float top = std::max(content.y, at);
            const float bottom = std::min(content.y + content.h, at + stroke);
            if (top < bottom) {
                const Rect rule{content.x, top, content.w, bottom - top};
                push_cmd(DrawCmd{DrawCmdKind::RoundedRect, rule, 0.5f * rule.h, 0.0f,
                                 node.style.border_rgba, 0, idx, 0, 0, 0, 0, {}, TextAlign::Start});
            }
            continue;
        }
        if (kind == TranscriptBlockKind::CodeBlock) {
            const auto top = std::max(content.y, y);
            const auto bottom = std::min(content.y + content.h, y + line_h);
            if (top < bottom) fill(Rect{content.x, top, content.w, bottom - top}, node.style.fill_rgba);
        }
        if (text.empty()) continue;
        if (bar != nullptr && current) {
            const auto range = transcript.viewport_line_range(line);
            const auto& hits = bar->search.hits();
            const auto query_length = bar->search.query().size();
            auto hit = std::lower_bound(hits.begin(), hits.end(), range,
                [](const auto& item, const TranscriptLineRange& row) {
                    return item.entry_id > row.entry_id || (item.entry_id == row.entry_id && item.offset >= row.end);
                });
            for (; hit != hits.end() && hit->entry_id == range.entry_id && hit->offset + query_length > range.begin; ++hit) {
                const auto first = std::max(range.begin, hit->offset) - range.begin;
                const auto last = std::min(range.end, hit->offset + query_length) - range.begin;
                const float start_cell = transcript.viewport_cell_at(line, first);
                const float x = content.x + start_cell * cell;
                const float width = (transcript.viewport_cell_at(line, last) - start_cell) * cell;
                const float top = std::max(y, content.y);
                const float bottom = std::min(y + line_h, content.y + content.h);
                fill(Rect{x, top, width, bottom - top}, *hit == *current ? 0xc77a1affu : 0x5c4a12ffu);
            }
        }
        if (!popup_active_in_frame_) {
            const auto [from, to] = transcript.viewport_selection_cells(line);
            const float select_left = content.x + from * cell;
            const float select_right = std::min(content.x + to * cell, content.x + content.w);
            const float select_top = std::max(content.y, y);
            const float select_bottom = std::min(content.y + content.h, y + line_h);
            if (select_left < select_right && select_top < select_bottom) {
                const Rect selection{select_left, select_top, select_right - select_left,
                                     select_bottom - select_top};
                push_cmd(DrawCmd{DrawCmdKind::FillRect, selection, 0.0f, 0.0f,
                                 (node.style.accent_rgba & 0xffffff00u) | 0x64u,
                                 0, idx, 0, 0.0f, 0.0f, 0.0f, {}, TextAlign::Start});
            }
        }
        const auto balance = transcript.viewport_balance(line);
        if (balance.byte != std::string_view::npos) {
            const float offset = static_cast<float>(balance.column) * cell;
            label(Rect{content.x, y, offset, line_h}, text.substr(0, balance.byte - 1), cell);
            label(Rect{content.x + offset, y, content.w - offset, line_h}, text.substr(balance.byte), cell);
        } else {
            label(Rect{content.x, y, content.w, line_h}, text, cell, kind == TranscriptBlockKind::Heading);
        }
    }
        if (!popup_active_in_frame_ && viewport.scroll_y < viewport.max_scroll_y &&
            content.w >= 140.0f && content.h >= 40.0f) {
            const Rect button{content.x + content.w - 134.0f, content.y + content.h - 30.0f, 128.0f, 24.0f};
            const bool unread = node.transcript->has_unread_tail();
            const std::string_view caption = unread ? "New messages" : "Jump to latest";
            const std::uint32_t border = unread ? node.style.accent_rgba : node.style.border_rgba;
            push_cmd(DrawCmd{DrawCmdKind::RoundedRect, button, node.style.radius, 1.0f,
                             node.style.fill_rgba, border, idx, 0, 0.0f, 0.0f, 0.0f, {}, TextAlign::Center});
            push_cmd(DrawCmd{DrawCmdKind::TextRun, button, 0.0f, 0.0f,
                             node.style.text_rgba, 0, idx, 0, 0.0f, 0.0f, 0.0f, caption, TextAlign::Center});
            push_hit(HitEntry{button, idx, static_cast<std::uint32_t>(hit_count_), HitRole::TranscriptLatest,
                              0, "transcript_jump_to_latest", node.session_id});
        }
    push_cmd(DrawCmd{DrawCmdKind::ClipPop, content, 0, 0, 0, 0, idx, 0, 0, 0, 0, {}, TextAlign::Start});
}

void WidgetRenderer::paint_cursor(const WidgetNode& node, std::uint32_t idx, Rect r,
                                  const ResponsiveMetrics& metrics, std::uint64_t anim_step) {
    if (node.cursor_look == sync::CursorLook::None) return;
    if (node.kind == WidgetKind::CursorPip || node.cursor_look != sync::CursorLook::Pulse) {
        const auto kind = node.cursor_look == sync::CursorLook::Outline ? DrawCmdKind::StrokeRect : DrawCmdKind::CursorCell;
        const auto ink = node.cursor_look == sync::CursorLook::Pulse ? node.style.accent_rgba :
                         node.cursor_look == sync::CursorLook::Red ? 0xEA3D38FFu : 0x555555FFu;
        push_cmd(DrawCmd{kind, Rect{r.x, r.y, 17.3f * metrics.zoom_k, 28.0f * metrics.zoom_k},
                         3.36f * metrics.zoom_k, 1.0f, ink,
                         static_cast<std::uint32_t>(node.cursor_look), idx, node.cursor_agents, 1.0f, 0.0f, 0.0f, {}, TextAlign::Start});
        return;
    }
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
        const float glow = lamps == 1 ? (prompt_motion_ ? lamp_gain(anim_step, false) : 1.0f)
                                      : (l == active_lamp ? 1.0f : 0.35f);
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
        if (node.transcript != nullptr && node.transcript_hide_mode != nullptr) {
            Rect body = r;
            const float pad = node.style.padding;
            const float h = node.transcript_cursor_height;
            const float other = (node.transcript_find ? SessionTranscript::kViewportLineHeight : 0.0f) +
                                (node.held_preview.empty() ? 0.0f : SessionTranscript::kViewportLineHeight);
            if (h > 0 && r.h >= h + 2.0f * pad + other) {
                body.h -= h;
                paint_cursor(node, idx, Rect{r.x + pad, r.y + body.h - pad, std::max(0.0f, r.w - 2.0f * pad), h},
                             metrics, anim_step);
            }
            paint_transcript(node, idx, body, metrics, anim_step);
        } else if (node.row_height > 0.0f && boxes_[idx].last_virtual_row > boxes_[idx].first_virtual_row) {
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
        const bool prompt_active = focused && node.enabled && !popup_active_in_frame_;
        push_cmd(DrawCmd{DrawCmdKind::RoundedRect, r, node.style.radius, node.style.border_width,
                         node.style.fill_rgba, prompt_active ? node.style.accent_rgba : node.style.border_rgba,
                         idx, 0, 0.0f, 0.0f, 0.0f, {}, node.style.text_align});
        const PromptLayout layout(node, r, metrics.zoom_k);
        if (layout.clip.w <= 0.0f || layout.clip.h <= 0.0f) break;

        const std::size_t sel_from = std::min(layout.anchor, layout.caret);
        const std::size_t sel_to = std::max(layout.anchor, layout.caret);
        const float right = layout.clip.x + layout.clip.w;
        for (std::size_t row = 0, start = layout.first; row < layout.visible_rows; ++row) {
            const PromptLine line = layout.line_at(start);
            const Rect rect = layout.row_rect(row);
            if (prompt_active) {
                const std::size_t from = std::max(sel_from, line.start);
                const std::size_t to = std::min(sel_to, line.next);
                if (from < to) {
                    const float mark_w = std::min(2.0f * metrics.zoom_k, rect.w);
                    const float x = std::min(layout.x_at(line, from), right - mark_w);
                    const float end_x = layout.x_at(line, to) + (to > line.end ? mark_w : 0.0f);
                    const float width = std::min(right - x, std::max(mark_w, end_x - x));
                    push_cmd(DrawCmd{DrawCmdKind::PromptSelection, Rect{x, rect.y, width, rect.h},
                                     3.0f, 0.0f, 0x5CB4EF55u, 0, idx,
                                     static_cast<std::uint32_t>(from), static_cast<float>(to - from),
                                     0.0f, 0.0f, layout.text.substr(from, to - from), TextAlign::Start});
                }
                if (sel_from == sel_to && layout.owns_caret(line)) {
                    const bool at_end = layout.caret == node.text.size();
                    const float gap = at_end && line.start != line.end ? 2.0f * metrics.zoom_k : 0.0f;
                    const Rect caret = composer_caret(rect, layout.x_at(line, layout.caret) + gap,
                                                     metrics.zoom_k, at_end);
                    if (caret.w > 0.0f) {
                        const float radius = std::min({3.36f * metrics.zoom_k, caret.w * 0.5f, caret.h * 0.5f});
                        const auto alpha = prompt_motion_
                            ? static_cast<std::uint32_t>(std::lround(255 * lamp_gain(anim_step, true))) : 255u;
                        push_cmd(DrawCmd{DrawCmdKind::PromptCaret, caret, radius, 0.0f,
                                         (kCaretInk & 0xffffff00u) | alpha, 0, idx,
                                         static_cast<std::uint32_t>(layout.caret), 0.0f, 0.0f, 0.0f, {}, TextAlign::Start});
                    }
                }
            }
            if (line.start != line.end) {
                push_cmd(DrawCmd{DrawCmdKind::PromptText, rect, 0.0f, 0.0f, node.style.text_rgba, 0, idx,
                                 0, layout.advance, 0.0f, 0.0f,
                                 layout.text.substr(line.start, line.end - line.start), TextAlign::Start});
            }
            if (line.last) break;
            start = line.next;
        }
        break;
    }
    case WidgetKind::Badge:
        push_cmd(DrawCmd{DrawCmdKind::BadgePill, r, node.style.radius, 0.0f, node.style.accent_rgba,
                         node.style.text_rgba, idx, 0, 0.0f, 0.0f, 0.0f, node.label, node.style.text_align});
        break;
    case WidgetKind::CursorPip:
    case WidgetKind::KnightRider:
        paint_cursor(node, idx, r, metrics, anim_step);
        break;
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

// Keep complete groups together across columns. At narrow widths the
// description goes below its key. Only fully visible rows emit draw commands.
void WidgetRenderer::paint_help(HelpSheet& help) {
    const float w = last_vp_w_;
    const float h = last_vp_h_;
    const float margin = std::min({18.0f, w * 0.04f, h * 0.04f});
    const float available = std::max(0.0f, w - 4 * margin);
    const float gap = 24;
    float keys = 0;
    float labels = 0;
    for (const auto& row : help.rows) {
        keys = std::max(keys, 16.0f + 8 * static_cast<float>(row.key.size()));
        labels = std::max(labels, 8.0f * static_cast<float>(row.label.size()));
    }
    const float desired = keys + 12 + labels;
    const std::size_t columns = available >= 3 * desired + 2 * gap ? 3 : available >= 2 * desired + gap ? 2 : 1;
    const float column_w = std::min(desired, available);
    const bool stacked = column_w < desired;
    help.line = stacked ? 46.0f : 26.0f;
    const auto n = help.rows.size();
    std::size_t cuts[4] = {0, n, n, n};
    std::size_t col = 1;
    for (std::size_t i = 1; i < n && col < columns; ++i) {
        if (!help.rows[i].key.empty()) continue;
        const auto target = n * col / columns;
        std::size_t next = i + 1;
        while (next < n && !help.rows[next].key.empty()) ++next;
        if (i >= target || i + next >= 2 * target) cuts[col++] = i;
    }
    const auto used = col;
    std::size_t longest = 0;
    for (std::size_t i = 0; i < used; ++i) longest = std::max(longest, cuts[i+1] - cuts[i]);
    const float body_h = static_cast<float>(longest) * help.line;
    const float header = 32;
    const float card_w = column_w * static_cast<float>(used) + gap * static_cast<float>(used - 1) + 2 * margin;
    const float card_h = std::min(h - 2 * margin, body_h + header + 2 * margin);
    const Rect card{(w - card_w) / 2, (h - card_h) / 2, card_w, card_h};
    const float left = card.x + margin;
    const float top = card.y + margin + header;
    const float visible = std::max(0.0f, card_h - header - 2 * margin);
    help.limit = std::max(0.0f, body_h - visible);
    help.scroll = std::clamp(help.scroll, 0.0f, help.limit);
    help.page = std::max(help.line, visible - help.line);
    const auto text = [&](Rect box, std::string_view value, std::uint32_t ink) {
        push_cmd(DrawCmd{DrawCmdKind::TextRun, box, 0, 0, ink, 0, kInvalidNode,
                         0, 0, 0, 0, value, TextAlign::Start, true});
    };
    push_cmd(DrawCmd{DrawCmdKind::FillRect, {0, 0, w, h}, 0, 0, 0x00000080u, 0, kInvalidNode, 0, 0, 0, 0, {}});
    push_cmd(DrawCmd{DrawCmdKind::RoundedRect, card, 12, 1, 0x0c0f13ffu, 0x46494effu,
                     kInvalidNode, 0, 0, 0, 0, {}});
    const float right = card.x + card.w - margin;
    text({left, card.y + margin, std::max(0.0f, right - left - 96), 20}, "nexus help", 0xffffffffu);
    text({std::max(left, right - 88), card.y + margin, std::min(88.0f, right - left), 20},
         "[Esc] Close", 0xc8cbd0ffu);
    for (std::size_t i = 0; i < used; ++i) {
        const float x = left + static_cast<float>(i) * (column_w + gap);
        for (std::size_t j = cuts[i]; j < cuts[i+1]; ++j) {
            const float y = top + static_cast<float>(j - cuts[i]) * help.line - help.scroll;
            if (y < top || y + help.line > top + visible + 0.01f) continue;
            const auto& row = help.rows[j];
            if (row.key.empty()) {
                text({x, y, column_w, 22}, row.label, 0x86c5ffffu);
                continue;
            }
            const float pill = std::min(column_w, 16.0f + 8 * static_cast<float>(row.key.size()));
            push_cmd(DrawCmd{DrawCmdKind::RoundedRect, {x, y, pill, 22}, 5, 0, 0x303030ffu, 0,
                             kInvalidNode, 0, 0, 0, 0, {}});
            text({x + 8, y, std::max(0.0f, pill - 16), 22}, row.key, 0xffffffffu);
            const float offset = stacked ? 0 : keys + 12;
            text({x + offset, y + (stacked ? 22 : 0), column_w - offset, 22}, row.label, 0xf3f3f3ffu);
        }
    }
}

RenderedFrame WidgetRenderer::render_frame(const WidgetTree& tree,
                                           const DiagnosticBannerState* diagnostics,
                                           std::size_t diagnostic_count,
                                           const ClientLock& lock,
                                           const ResponsiveMetrics& metrics,
                                           std::uint64_t anim_step,
                                           const QuestionOverlay* question,
                                           const SessionMenuOverlay* session_menu,
                                           const NativeTabStrip* tab_strip,
                                           std::string_view session_status,
                                           bool session_status_error,
                                           HelpSheet* help) {
    arena_.reset();
    composer_zoom_ = metrics.zoom_k;
    last_vp_w_ = std::max(1.0f, metrics.viewport_w);
    last_vp_h_ = std::max(1.0f, metrics.viewport_h);

    const std::size_t n = tree.nodes().size();
    node_count_ = n;
    const std::size_t menu_commands = session_menu ? 1 + 4 * session_menu->rows.size() : 0;
    const std::size_t strip_commands = tab_strip ? 5 + 4 * tab_strip->layout.tabs.size() : 0;
    const auto held_count = std::count_if(tree.nodes().begin(), tree.nodes().end(),
        [](const WidgetNode& node) { return node.transcript && !node.held_preview.empty(); });
    cmd_cap_ = std::min(kMaxDrawCmds, std::max<std::size_t>(256u, n * 8u + 64u + menu_commands + strip_commands)
                                       + held_count * kHeldCommandBudget);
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

    popup_active_in_frame_ = help != nullptr || question != nullptr || has_open_menu_or_popup(tree);

    Rect content_bounds{
        metrics.content_left,
        metrics.content_top,
        std::max(1.0f, metrics.content_right - metrics.content_left),
        std::max(1.0f, metrics.content_bottom - metrics.content_top),
    };
    if (!session_status.empty()) {
        const float height = std::min(36.0f, content_bounds.h);
        const Rect banner{content_bounds.x, content_bounds.y, content_bounds.w, height};
        push_cmd(DrawCmd{DrawCmdKind::DiagnosticOverlay, banner, 6.0f, 1.0f,
                         session_status_error ? 0x831A18E0u : 0x614510E0u,
                         session_status_error ? 0xEA3D38FFu : 0xE7A736FFu,
                         kInvalidNode, 0, 0.0f, 0.0f, 0.0f, session_status, TextAlign::Start});
        content_bounds.y += height;
        content_bounds.h = std::max(0.0f, content_bounds.h - height);
    }
    if (n > 0 && boxes_ != nullptr) {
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

    if (tab_strip && tab_strip->layout.visible) {
        const auto& strip = tab_strip->layout;
        const auto& style = tab_strip->style;
        const float left = metrics.safe.left;
        const float right = last_vp_w_ - metrics.safe.right;
        const Rect bar{left, metrics.safe.top, std::max(0.0f, right - left), strip.header_height};
        push_cmd(DrawCmd{DrawCmdKind::FillRect, bar, 0, 0, style.bg_color,
                         0, kInvalidNode, 0, 0, 0, 0, {}});
        const Rect divider{left, strip.divider_y, bar.w, strip.divider_height};
        push_cmd(DrawCmd{DrawCmdKind::FillRect, divider, 0, 0, style.divider_color,
                         0, kInvalidNode, 0, 0, 0, 0, {}});
        const Rect lane{strip.lane_x, strip.strip_y, strip.lane_width, strip.strip_height};
        push_cmd(DrawCmd{DrawCmdKind::ClipPush, lane, 0, 0, 0, 0, kInvalidNode, 0, 0, 0, 0, {}});
        for (std::size_t i = 0; i < strip.tabs.size(); ++i) {
            const auto& tab = strip.tabs[i];
            if (tab.x >= lane.x + lane.w) break;
            if (strip.clipped_tab(tab).w <= 0.0f) continue;
            const float width = tab.w;
            if (tab.selected) {
                push_cmd(DrawCmd{DrawCmdKind::RoundedRect, {tab.x, tab.y, width, tab.h},
                                 style.selected_radius, 0, style.selected_fill,
                                 0, kInvalidNode, 0, 0, 0, 0, {}});
            }
            const float padding = style.padding_x * metrics.zoom_k;
            const float text_width = width - 2 * padding;
            const float pip_space = tab.working || tab.unread ? 10.0f : 0.0f;
            if (text_width > pip_space) {
                const bool account = tab.selected && strip.account_width > 0.0f;
                const Rect title{tab.x + padding, tab.y, text_width - pip_space, account ? tab.h * 0.5f : tab.h};
                push_cmd(DrawCmd{DrawCmdKind::TextRun, title, 0, 0,
                                 tab.selected ? style.selected_ink : style.ink,
                                 0, kInvalidNode, 0, 0, 0, 0, tab_strip->tabs.tabs()[i].title, TextAlign::Start, true});
                if (account) {
                    const Rect caption{strip.account_x, tab.y + title.h, strip.account_width, tab.h - title.h};
                    push_cmd(DrawCmd{DrawCmdKind::TextRun, caption, 0, 0, style.selected_ink,
                                     0, kInvalidNode, 0, 0, 0, 0, strip.account_caption, TextAlign::Start, true});
                }
            }
            if (pip_space != 0.0f && text_width >= 2 * pip_space) {
                const Rect pip{tab.x + width - padding - 6.0f, tab.y + (tab.h - 6.0f) * 0.5f, 6.0f, 6.0f};
                push_cmd(DrawCmd{DrawCmdKind::RoundedRect, pip, 3, 0, style.accent_color,
                                 0, kInvalidNode, 0, 0, 0, 0, {}});
            }
        }
        push_cmd(DrawCmd{DrawCmdKind::ClipPop, lane, 0, 0, 0, 0, kInvalidNode, 0, 0, 0, 0, {}});
        if (strip.show_clock && strip.clock_width > 0.0f) {
            const Rect clock_rect{strip.clock_x, strip.strip_y, strip.clock_width, strip.strip_height};
            push_cmd(DrawCmd{DrawCmdKind::TextRun, clock_rect, 0, 0, 0xF3F3F3FFu,
                             0, kInvalidNode, 0, 0, 0, 0, strip.clock_text, TextAlign::End, true});
        }
    }

    if (session_menu && !session_menu->rows.empty()) {
        constexpr std::uint32_t blue = 0x86C5FFFFu;
        constexpr std::uint32_t grey = 0x777777FFu;
        constexpr std::uint32_t red = 0xEA3D38FFu;
        const WidgetStyle defaults;
        push_cmd(DrawCmd{DrawCmdKind::RoundedRect, session_menu->bounds, 10.0f, 0.0f,
                         0x2A2A2AFFu, 0, kInvalidNode, 0, 0, 0, 0, {}});
        for (const auto& row : session_menu->rows) {
            const Rect r = row.rect;
            if (row.highlighted) {
                push_cmd(DrawCmd{DrawCmdKind::RoundedRect, r, defaults.radius, 0.0f,
                                 0x86C5FF80u, 0, kInvalidNode, 0, 0, 0, 0, {}});
            }
            const auto pip_color = row.cursor == sync::CursorLook::Pulse ? blue :
                                   row.cursor == sync::CursorLook::Red ? red : grey;
            if (row.cursor != sync::CursorLook::None && r.w >= 52.0f && r.h >= 8.0f) {
                const Rect pip{r.x + 14.0f, r.y + (r.h - 8.0f) * 0.5f, 8.0f, 8.0f};
                const auto pip_kind = row.cursor == sync::CursorLook::Outline ?
                                      DrawCmdKind::StrokeRect : DrawCmdKind::RoundedRect;
                push_cmd(DrawCmd{pip_kind, pip, 4.0f, 1.0f, pip_color, 0, kInvalidNode, 0, 0, 0, 0, {}});
            }
            const Rect label{r.x + 30.0f, r.y, std::max(0.0f, r.w - 60.0f), r.h};
            if (!row.label.empty() && label.w > 0.0f && r.h >= 16.0f) {
                push_cmd(DrawCmd{DrawCmdKind::TextRun, label, 0, 0, defaults.text_rgba,
                                 0, kInvalidNode, 0, 0, 0, 0, row.label, TextAlign::Start, true});
            }
            if (row.selected && r.w >= 32.0f && r.h >= 16.0f) {
                const Rect mark{r.x + r.w - 27.0f, r.y, 24.0f, r.h};
                push_cmd(DrawCmd{DrawCmdKind::TextRun, mark, 0, 0, blue,
                                 0, kInvalidNode, 0, 0, 0, 0, "✓", TextAlign::Start, true});
            }
        }
    }

    if (question != nullptr) {
        const WidgetStyle style;
        push_cmd(DrawCmd{DrawCmdKind::FillRect, Rect{0, 0, last_vp_w_, last_vp_h_}, 0, 0,
                         0x00000080u, 0, kInvalidNode, 0, 0, 0, 0, {}, TextAlign::Start});
        push_cmd(DrawCmd{DrawCmdKind::RoundedRect, question->card, style.radius, style.border_width,
                         style.fill_rgba, style.border_rgba, kInvalidNode, 0, 0, 0, 0, {}, TextAlign::Center});
        push_cmd(DrawCmd{DrawCmdKind::TextRun, question->card, 0, 0,
                         style.text_rgba, 0, kInvalidNode, 0, 0, 0, 0, question->title, TextAlign::Center});
    }

    if (help) paint_help(*help);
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
    if (!std::isfinite(px) || !std::isfinite(py) || px < 0.0f || py < 0.0f ||
        px >= last_vp_w_ || py >= last_vp_h_) return nullptr;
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

std::optional<std::size_t> WidgetRenderer::composer_offset_at(const WidgetNode& node, float px, float py) const noexcept {
    if (popup_active_in_frame_ || !boxes_ || node.id >= node_count_ || !boxes_[node.id].visible ||
        node.kind != WidgetKind::Composer || !node.enabled || !std::isfinite(px) || !std::isfinite(py)) {
        return std::nullopt;
    }
    const PromptLayout layout(node, boxes_[node.id].rect, composer_zoom_);
    return draft_edit::grapheme::floor(node.text, layout.offset_at(px, py));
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
    if (hit->role == HitRole::TranscriptLatest) {
        return UiAction{UiActionKind::JumpToTranscriptLatest, hit->widget_id, hit->action_id, 0, hit->session_id};
    }
    focused_widget_id_ = hit->widget_id;
    return UiAction{UiActionKind::ActivateWidget, hit->widget_id, hit->action_id, 0};
}

UiAction WidgetRenderer::route_key(const KeyEvent& ev,
                                   const WidgetTree& tree,
                                   const ClientLock& lock,
                                   const ResponsiveMetrics& metrics) {
    if (!lock.draws_content()) {
        return UiAction{UiActionKind::BlockedWhileLocked, kInvalidNode, {}, 0};
    }
    const bool cmd = ev.mac_mode ? ev.super_or_cmd : (ev.ctrl || ev.alt);
    if (cmd && ev.key == KeyCode::CharN && !ev.shift && !ev.repeated &&
        (!ev.mac_mode || (!ev.ctrl && !ev.alt))) {
        return UiAction{UiActionKind::ShortcutNewSession, kInvalidNode, "new_session", 0};
    }
    if (cmd && ev.key == KeyCode::CharK) return UiAction{UiActionKind::ShortcutQuickSwitcher, kInvalidNode, "quick_switcher", 0};
    if (cmd && ev.key == KeyCode::CharT && ev.shift) return UiAction{UiActionKind::ShortcutUndoCloseTab, kInvalidNode, "undo_close_tab", 0};
    if (cmd && ev.key == KeyCode::CharT && !ev.shift) return UiAction{UiActionKind::ShortcutNewTerminal, kInvalidNode, "new_terminal", 0};
    if (cmd && ev.key == KeyCode::CharW) return UiAction{UiActionKind::ShortcutCloseTab, kInvalidNode, "close_tab", 0};
    if (cmd && ev.key == KeyCode::CharF) return UiAction{UiActionKind::ShortcutFind, kInvalidNode, "find", 0};
    if (cmd && ev.key == KeyCode::CharH) return UiAction{UiActionKind::ShortcutToggleHideMode, kInvalidNode, "hide_mode", 0};

    const bool popup_active = has_open_menu_or_popup(tree);
    if (ev.key == KeyCode::Escape && popup_active) {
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
