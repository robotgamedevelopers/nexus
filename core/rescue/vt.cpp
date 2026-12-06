#include "rescue/rescue.h"

#include <algorithm>
#include <utility>

namespace nexus::core::rescue {

namespace {

std::uint16_t clamp_u16(std::uint32_t v) noexcept { return v > 65535u ? static_cast<std::uint16_t>(65535u) : static_cast<std::uint16_t>(v); }
bool execute_c0(Grid& grid, std::uint8_t ch) noexcept {
    switch (ch) {
    case 0x08: grid.backspace(); return true;
    case 0x09: grid.tab(); return true;
    case 0x0A: case 0x0B: case 0x0C: grid.newline(); return true;
    case 0x0D: grid.carriage_return(); return true;
    default: return ch < 0x20u;
    }
}

} // namespace

bool Utf8Decoder::feed(std::uint8_t b, std::uint32_t& out_cp) noexcept {
    if (b < 0x80u) { if (need != 0) reset(); out_cp = b; return true; }
    if ((b & 0xC0u) == 0x80u) {
        if (need == 0) { out_cp = 0xFFFDu; return true; }
        cp = (cp << 6u) | (b & 0x3Fu);
        if (--need == 0) { out_cp = (cp >= min_cp && cp <= 0x10FFFFu && (cp < 0xD800u || cp > 0xDFFFu)) ? cp : 0xFFFDu; reset(); return true; }
        return false;
    }
    if ((b & 0xE0u) == 0xC0u) { cp = b & 0x1Fu; need = 1; min_cp = 0x80u; return false; }
    if ((b & 0xF0u) == 0xE0u) { cp = b & 0x0Fu; need = 2; min_cp = 0x800u; return false; }
    if ((b & 0xF8u) == 0xF0u) { cp = b & 0x07u; need = 3; min_cp = 0x10000u; return false; }
    reset(); out_cp = 0xFFFDu; return true;
}

void VtParser::reset() noexcept { state_ = VtState::ground; utf8_.reset(); clear_csi(); osc_len_ = 0; osc_overflow_ = false; osc_truncated_count_ = 0; bytes_fed_ = 0; }

void VtParser::clear_csi() noexcept {
    std::fill_n(params_, kMaxCsiParams, 0u); std::fill_n(has_param_, kMaxCsiParams, false);
    param_count_ = intermediate_count_ = 0; csi_private_ = subparam_skip_ = false;
}

std::uint32_t VtParser::param_or(std::size_t idx, std::uint32_t fallback) const noexcept { return (idx < param_count_ && has_param_[idx] && params_[idx] > 0) ? params_[idx] : fallback; }

void VtParser::dispatch_esc(Grid& grid, std::uint8_t ch) noexcept {
    if (intermediate_count_ == 0) {
        switch (ch) {
        case '[': clear_csi(); state_ = VtState::csi_entry; return;
        case ']': osc_len_ = 0; osc_overflow_ = false; state_ = VtState::osc_string; return;
        case 'P': state_ = VtState::dcs_ignore; return;
        case '7': grid.save_cursor(); break; case '8': grid.restore_cursor(); break;
        case 'D': grid.newline(); break; case 'E': grid.carriage_return(); grid.newline(); break;
        case 'M': grid.reverse_index(); break; case 'c': grid.reset(); break;
        default: break;
        }
    }
    state_ = VtState::ground;
}

void VtParser::dispatch_private_mode(Grid& grid, bool enable) noexcept {
    for (std::uint8_t i = 0; i < param_count_; ++i) {
        if (!has_param_[i]) continue;
        switch (params_[i]) {
        case 6: grid.set_origin_mode(enable); grid.move_cursor(0, 0); break;
        case 7: grid.set_autowrap(enable); break;
        case 25: grid.set_cursor_visible(enable); break;
        case 47: case 1047: case 1049: enable ? grid.enter_alt_screen() : grid.leave_alt_screen(); break;
        default: break;
        }
    }
}

void VtParser::dispatch_sgr(Grid& grid) noexcept {
    if (param_count_ == 0) { grid.set_cur_attrs(0); grid.set_cur_fg(default_fg()); grid.set_cur_bg(default_bg()); return; }
    static constexpr std::pair<std::uint8_t, std::uint8_t> kAttrOn[] = {{1, attr::bold}, {2, attr::dim}, {4, attr::underline}, {5, attr::blink}, {7, attr::inverse}};
    static constexpr std::pair<std::uint8_t, std::uint8_t> kAttrOff[] = {{22, attr::bold | attr::dim}, {24, attr::underline}, {25, attr::blink}, {27, attr::inverse}};
    for (std::size_t i = 0; i < param_count_; ++i) {
        std::uint32_t p = has_param_[i] ? params_[i] : 0;
        if (p == 0) { grid.set_cur_attrs(0); grid.set_cur_fg(default_fg()); grid.set_cur_bg(default_bg()); }
        else if (p >= 30 && p <= 37) grid.set_cur_fg(indexed_color(static_cast<std::uint8_t>(p - 30)));
        else if (p == 39) grid.set_cur_fg(default_fg());
        else if (p >= 40 && p <= 47) grid.set_cur_bg(indexed_color(static_cast<std::uint8_t>(p - 40)));
        else if (p == 49) grid.set_cur_bg(default_bg());
        else if (p >= 90 && p <= 97) grid.set_cur_fg(indexed_color(static_cast<std::uint8_t>(p - 82)));
        else if (p >= 100 && p <= 107) grid.set_cur_bg(indexed_color(static_cast<std::uint8_t>(p - 92)));
        else if ((p == 38 || p == 48) && i + 2 < param_count_ && has_param_[i + 1]) {
            bool fg = (p == 38);
            if (params_[i + 1] == 5) {
                Color c = indexed_color(static_cast<std::uint8_t>(std::min<std::uint32_t>(params_[i + 2], 255u)));
                fg ? grid.set_cur_fg(c) : grid.set_cur_bg(c); i += 2;
            } else if (params_[i + 1] == 2 && i + 4 < param_count_) {
                Color c = rgb_color(static_cast<std::uint8_t>(std::min<std::uint32_t>(params_[i + 2], 255u)),
                                    static_cast<std::uint8_t>(std::min<std::uint32_t>(params_[i + 3], 255u)),
                                    static_cast<std::uint8_t>(std::min<std::uint32_t>(params_[i + 4], 255u)));
                fg ? grid.set_cur_fg(c) : grid.set_cur_bg(c); i += 4;
            }
        } else {
            for (auto [k, mask] : kAttrOn) if (p == k) grid.set_cur_attrs(static_cast<std::uint8_t>(grid.cur_attrs() | mask));
            for (auto [k, mask] : kAttrOff) if (p == k) grid.set_cur_attrs(static_cast<std::uint8_t>(grid.cur_attrs() & ~mask));
        }
    }
}

void VtParser::dispatch_csi(Grid& grid, std::uint8_t ch) noexcept {
    if (intermediate_count_ > 0) return;
    if (csi_private_) { if (ch == 'h' || ch == 'l') dispatch_private_mode(grid, ch == 'h'); return; }
    std::uint32_t u1 = param_or(0, 1);
    std::int32_t p1 = static_cast<std::int32_t>(u1);
    switch (ch) {
    case 'A': grid.move_cursor_rel(-p1, 0); break; case 'B': grid.move_cursor_rel(p1, 0); break;
    case 'C': grid.move_cursor_rel(0, p1); break; case 'D': grid.move_cursor_rel(0, -p1); break;
    case 'E': grid.move_cursor_rel(p1, 0); grid.carriage_return(); break; case 'F': grid.move_cursor_rel(-p1, 0); grid.carriage_return(); break;
    case 'G': grid.move_cursor(grid.origin_mode() ? static_cast<std::int32_t>(grid.cursor_row() - grid.scroll_top()) : static_cast<std::int32_t>(grid.cursor_row()), p1 - 1); break;
    case 'H': case 'f': grid.move_cursor(p1 - 1, static_cast<std::int32_t>(param_or(1, 1)) - 1); break;
    case 'd': grid.move_cursor(p1 - 1, grid.cursor_col()); break;
    case 'J': grid.erase_in_display(clamp_u16(has_param_[0] ? params_[0] : 0)); break;
    case 'K': grid.erase_in_line(clamp_u16(has_param_[0] ? params_[0] : 0)); break;
    case 'L': grid.insert_lines(clamp_u16(u1)); break; case 'M': grid.delete_lines(clamp_u16(u1)); break;
    case 'P': grid.delete_chars(clamp_u16(u1)); break; case 'X': grid.erase_chars(clamp_u16(u1)); break; case '@': grid.insert_chars(clamp_u16(u1)); break;
    case 'S': grid.scroll_up(grid.scroll_top(), grid.scroll_bottom(), clamp_u16(param_or(0, 1))); break;
    case 'T': grid.scroll_down(grid.scroll_top(), grid.scroll_bottom(), clamp_u16(param_or(0, 1))); break;
    case 'r': { std::uint32_t br = param_or(1, grid.rows()); grid.set_scroll_region(static_cast<std::uint16_t>(p1 - 1), br > 0 ? clamp_u16(br - 1) : std::uint16_t(0)); break; }
    case 's': grid.save_cursor(); break; case 'u': grid.restore_cursor(); break; case 'm': dispatch_sgr(grid); break;
    default: break;
    }
}

void VtParser::feed(Grid& grid, const std::uint8_t* data, std::size_t len) noexcept {
    if (!data || len == 0) return;
    bytes_fed_ += len;
    for (std::size_t i = 0; i < len; ++i) {
        std::uint8_t b = data[i];
        if (b == 0x18u || b == 0x1Au) { utf8_.reset(); osc_len_ = 0; osc_overflow_ = false; state_ = VtState::ground; continue; }
        if (b == 0x1Bu) { utf8_.reset(); if (state_ == VtState::osc_string) state_ = VtState::osc_escape; else { intermediate_count_ = 0; state_ = VtState::escape; } continue; }
        switch (state_) {
        case VtState::ground:
            if (b < 0x20u) { if (utf8_.need != 0) utf8_.reset(); execute_c0(grid, b); }
            else if (b != 0x7Fu) { std::uint32_t cp = 0; if (utf8_.feed(b, cp)) grid.put_cp(cp); }
            break;
        case VtState::escape:
            if (b < 0x20u) execute_c0(grid, b);
            else if (b <= 0x2Fu) { if (intermediate_count_ < 4) intermediates_[intermediate_count_++] = b; state_ = VtState::escape_intermediate; }
            else if (b <= 0x7Eu) dispatch_esc(grid, b);
            else if (b == 0x9Bu) { clear_csi(); state_ = VtState::csi_entry; }
            break;
        case VtState::escape_intermediate:
            if (b < 0x20u) execute_c0(grid, b);
            else if (b <= 0x2Fu) { if (intermediate_count_ < 4) intermediates_[intermediate_count_++] = b; }
            else if (b <= 0x7Eu) state_ = VtState::ground;
            break;
        case VtState::csi_entry: case VtState::csi_param: case VtState::csi_intermediate: case VtState::csi_ignore:
            if (b < 0x20u) { execute_c0(grid, b); break; }
            if (b == 0x7Fu) break;
            if (state_ == VtState::csi_entry && (b == '?' || b == '>' || b == '=' || b == '<')) { csi_private_ = (b == '?'); state_ = csi_private_ ? VtState::csi_param : VtState::csi_ignore; break; }
            if (state_ != VtState::csi_ignore && b >= '0' && b <= '9') {
                state_ = VtState::csi_param; if (subparam_skip_) break;
                if (param_count_ == 0) param_count_ = 1;
                std::size_t idx = param_count_ - 1; has_param_[idx] = true;
                if (params_[idx] < 100000u) params_[idx] = params_[idx] * 10u + static_cast<std::uint32_t>(b - '0');
            } else if (state_ != VtState::csi_ignore && b == ':') { state_ = VtState::csi_param; subparam_skip_ = true; }
            else if (state_ != VtState::csi_ignore && b == ';') {
                state_ = VtState::csi_param; subparam_skip_ = false; if (param_count_ == 0) param_count_ = 1;
                if (param_count_ < kMaxCsiParams) ++param_count_; else state_ = VtState::csi_ignore;
            } else if (b <= 0x2Fu) { if (intermediate_count_ < 4) intermediates_[intermediate_count_++] = b; if (state_ != VtState::csi_ignore) state_ = VtState::csi_intermediate; }
            else if (b >= 0x40u && b <= 0x7Eu) { if (state_ != VtState::csi_ignore) dispatch_csi(grid, b); state_ = VtState::ground; }
            else state_ = VtState::csi_ignore;
            break;
        case VtState::osc_string:
            if (b == 0x07u || b == 0x9Cu) { osc_len_ = 0; osc_overflow_ = false; state_ = VtState::ground; }
            else if (osc_len_ + 1 < kMaxOscBytes) osc_buf_[osc_len_++] = static_cast<char>(b);
            else if (!osc_overflow_) { osc_overflow_ = true; ++osc_truncated_count_; }
            break;
        case VtState::osc_escape:
            osc_len_ = 0; osc_overflow_ = false;
            if (b == '\\') state_ = VtState::ground;
            else { intermediate_count_ = 0; if (b >= 0x20u && b <= 0x7Eu) dispatch_esc(grid, b); else state_ = VtState::ground; }
            break;
        case VtState::dcs_ignore:
            if (b == 0x07u || b == 0x9Cu) state_ = VtState::ground;
            break;
        }
    }
}

} // namespace nexus::core::rescue
