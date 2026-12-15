#include "rescue/rescue.h"

#include <algorithm>

namespace nexus::core::rescue {

namespace {

template <typename T>
T clamp_val(T v, T lo, T hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

std::uint16_t copy_resized_rows(const std::vector<Cell>& src, std::uint16_t sc, std::uint16_t sr, std::uint16_t crow,
                                std::vector<Cell>& dst, std::uint16_t dc, std::uint16_t dr) noexcept {
    if (sc == 0 || sr == 0) return 0;
    std::uint16_t cc = std::min(sc, dc), cr = std::min(sr, dr), start = 0;
    if (sr > dr && crow >= dr) start = static_cast<std::uint16_t>(std::min<int>(crow + 1 - dr, sr - cr));
    for (std::uint16_t r = 0; r < cr; ++r)
        std::copy_n(&src[static_cast<std::size_t>(start + r) * sc], cc, &dst[static_cast<std::size_t>(r) * dc]);
    return start;
}

std::uint16_t translate_row(std::uint16_t row, std::uint16_t start, std::uint16_t nr) noexcept {
    std::uint16_t shifted = row > start ? static_cast<std::uint16_t>(row - start) : std::uint16_t(0);
    return std::min<std::uint16_t>(shifted, static_cast<std::uint16_t>(nr - 1));
}

} // namespace

void Grid::clear_range(Cell* dst, std::size_t count) noexcept { std::fill_n(dst, count, Cell{U' ', cur_fg_, cur_bg_, cur_attrs_, 1, true}); }

Status Grid::init(std::uint16_t cols, std::uint16_t rows, std::uint16_t scrollback_cap) {
    if (cols == 0 || rows == 0 || cols > kMaxCols || rows > kMaxRows || scrollback_cap > 20000)
        return {Code::invalid, 0, "grid dimensions out of bounds"};
    cols_ = cols; rows_ = rows; scrollback_cap_ = scrollback_cap;
    main_cells_.assign(static_cast<std::size_t>(cols_) * rows_, Cell{});
    alt_cells_.assign(static_cast<std::size_t>(cols_) * rows_, Cell{});
    scrollback_.assign(static_cast<std::size_t>(scrollback_cap_) * cols_, Cell{});
    reset();
    return {};
}

void Grid::reset() noexcept {
    scrollback_head_ = scrollback_len_ = scroll_top_ = cursor_col_ = cursor_row_ = 0;
    scroll_bottom_ = rows_ > 0 ? static_cast<std::uint16_t>(rows_ - 1) : 0;
    viewport_offset_ = 0; cursor_visible_ = autowrap_ = true;
    pending_wrap_ = alt_active_ = origin_mode_ = false; cur_attrs_ = 0; cur_fg_ = default_fg(); cur_bg_ = default_bg();
    decsc_[0] = {}; decsc_[1] = {}; main_return_ = {};
    std::fill(main_cells_.begin(), main_cells_.end(), Cell{});
    std::fill(alt_cells_.begin(), alt_cells_.end(), Cell{});
}

Status Grid::resize(std::uint16_t nc, std::uint16_t nr) {
    if (nc == 0 || nr == 0 || nc > kMaxCols || nr > kMaxRows) return {Code::invalid, 0, "resize dimensions out of bounds"};
    if (nc == cols_ && nr == rows_) return {};
    std::vector<Cell> nm(static_cast<std::size_t>(nc) * nr, Cell{}), na(static_cast<std::size_t>(nc) * nr, Cell{});
    std::uint16_t mc = copy_resized_rows(main_cells_, cols_, rows_, alt_active_ ? main_return_.row : cursor_row_, nm, nc, nr);
    std::uint16_t ac = copy_resized_rows(alt_cells_, cols_, rows_, alt_active_ ? cursor_row_ : std::uint16_t(0), na, nc, nr);
    if (scrollback_cap_ > 0 && nc != cols_) {
        std::vector<Cell> nsb(static_cast<std::size_t>(scrollback_cap_) * nc, Cell{});
        std::uint16_t cc = std::min(cols_, nc);
        for (std::uint16_t i = 0; i < scrollback_len_; ++i) {
            std::size_t slot = (static_cast<std::size_t>(scrollback_head_) + scrollback_cap_ - scrollback_len_ + i) % scrollback_cap_;
            std::copy_n(&scrollback_[slot * cols_], cc, &nsb[static_cast<std::size_t>(i) * nc]);
        }
        scrollback_.swap(nsb);
        scrollback_head_ = static_cast<std::uint16_t>(scrollback_len_ % scrollback_cap_);
    }
    main_cells_.swap(nm); alt_cells_.swap(na);
    cols_ = nc; rows_ = nr; scroll_top_ = 0; scroll_bottom_ = static_cast<std::uint16_t>(nr - 1);
    std::uint16_t max_col = static_cast<std::uint16_t>(nc - 1);
    cursor_col_ = clamp_val<std::uint16_t>(cursor_col_, 0, max_col); cursor_row_ = translate_row(cursor_row_, alt_active_ ? ac : mc, nr);
    decsc_[0].col = clamp_val<std::uint16_t>(decsc_[0].col, 0, max_col); decsc_[0].row = translate_row(decsc_[0].row, mc, nr);
    decsc_[1].col = clamp_val<std::uint16_t>(decsc_[1].col, 0, max_col); decsc_[1].row = translate_row(decsc_[1].row, ac, nr);
    main_return_.col = clamp_val<std::uint16_t>(main_return_.col, 0, max_col); main_return_.row = translate_row(main_return_.row, mc, nr);
    pending_wrap_ = false;
    viewport_offset_ = alt_active_ ? 0 : std::min<std::uint32_t>(viewport_offset_, scrollback_len_);
    return {};
}

void Grid::push_scrollback_row(const Cell* row_ptr) noexcept {
    if (scrollback_cap_ == 0 || cols_ == 0) return;
    std::copy_n(row_ptr, cols_, &scrollback_[static_cast<std::size_t>(scrollback_head_) * cols_]);
    scrollback_head_ = static_cast<std::uint16_t>((scrollback_head_ + 1) % scrollback_cap_);
    if (scrollback_len_ < scrollback_cap_) ++scrollback_len_;
    if (viewport_offset_ > 0 && viewport_offset_ < scrollback_len_) ++viewport_offset_;
}

void Grid::put_cp(std::uint32_t cp) noexcept {
    if (cols_ == 0 || rows_ == 0) return;
    if (pending_wrap_) { pending_wrap_ = false; if (autowrap_) { cursor_col_ = 0; newline(); } }
    active_buf()[static_cast<std::size_t>(cursor_row_) * cols_ + cursor_col_] = {cp, cur_fg_, cur_bg_, cur_attrs_, 1, true};
    if (cursor_col_ + 1 < cols_) ++cursor_col_;
    else if (autowrap_) pending_wrap_ = true;
}

void Grid::newline() noexcept { if (rows_ > 0) { pending_wrap_ = false; if (cursor_row_ == scroll_bottom_) scroll_up(scroll_top_, scroll_bottom_, 1); else if (cursor_row_ + 1 < rows_) ++cursor_row_; } }

void Grid::reverse_index() noexcept { if (rows_ > 0) { pending_wrap_ = false; if (cursor_row_ == scroll_top_) scroll_down(scroll_top_, scroll_bottom_, 1); else if (cursor_row_ > 0) --cursor_row_; } }

void Grid::carriage_return() noexcept { pending_wrap_ = false; cursor_col_ = 0; }
void Grid::backspace() noexcept { pending_wrap_ = false; if (cursor_col_ > 0) --cursor_col_; }
void Grid::tab() noexcept { if (cols_ > 0) { pending_wrap_ = false; cursor_col_ = std::min<std::uint16_t>(static_cast<std::uint16_t>((cursor_col_ / 8 + 1) * 8), static_cast<std::uint16_t>(cols_ - 1)); } }

void Grid::move_cursor(std::int32_t row, std::int32_t col, bool clamp_to_region) noexcept {
    if (cols_ == 0 || rows_ == 0) return;
    pending_wrap_ = false;
    const std::int64_t min_r = (origin_mode_ || clamp_to_region) ? scroll_top_ : 0;
    const std::int64_t max_r = (origin_mode_ || clamp_to_region) ? scroll_bottom_ : (rows_ - 1);
    const std::int64_t target_r = origin_mode_ ? static_cast<std::int64_t>(scroll_top_) + row : static_cast<std::int64_t>(row);
    cursor_row_ = static_cast<std::uint16_t>(clamp_val<std::int64_t>(target_r, min_r, max_r));
    cursor_col_ = static_cast<std::uint16_t>(clamp_val<std::int64_t>(col, 0, cols_ - 1));
}

void Grid::move_cursor_rel(std::int32_t drow, std::int32_t dcol) noexcept {
    if (cols_ == 0 || rows_ == 0) return;
    pending_wrap_ = false;
    const std::int64_t min_r = origin_mode_ ? scroll_top_ : 0;
    const std::int64_t max_r = origin_mode_ ? scroll_bottom_ : (rows_ - 1);
    cursor_row_ = static_cast<std::uint16_t>(clamp_val<std::int64_t>(static_cast<std::int64_t>(cursor_row_) + drow, min_r, max_r));
    cursor_col_ = static_cast<std::uint16_t>(clamp_val<std::int64_t>(static_cast<std::int64_t>(cursor_col_) + dcol, 0, cols_ - 1));
}

void Grid::set_scroll_region(std::uint16_t top, std::uint16_t bottom) noexcept {
    if (rows_ == 0) return;
    std::uint16_t b = bottom >= rows_ ? static_cast<std::uint16_t>(rows_ - 1) : bottom;
    scroll_top_ = top < b ? top : std::uint16_t(0); scroll_bottom_ = top < b ? b : static_cast<std::uint16_t>(rows_ - 1);
    cursor_col_ = 0; cursor_row_ = origin_mode_ ? scroll_top_ : std::uint16_t(0); pending_wrap_ = false;
}

void Grid::scroll_up(std::uint16_t top, std::uint16_t bottom, std::uint16_t n) noexcept {
    if (cols_ == 0 || rows_ == 0 || top > bottom || bottom >= rows_ || n == 0) return;
    std::uint16_t h = static_cast<std::uint16_t>(bottom - top + 1), cnt = std::min(n, h);
    Cell* buf = active_buf();
    if (!alt_active_ && top == 0 && scrollback_cap_ > 0)
        for (std::uint16_t i = 0; i < cnt; ++i) push_scrollback_row(&buf[static_cast<std::size_t>(i) * cols_]);
    if (cnt < h) std::copy_n(&buf[static_cast<std::size_t>(top + cnt) * cols_], static_cast<std::size_t>(h - cnt) * cols_, &buf[static_cast<std::size_t>(top) * cols_]);
    clear_range(&buf[static_cast<std::size_t>(bottom + 1 - cnt) * cols_], static_cast<std::size_t>(cnt) * cols_);
}

void Grid::scroll_down(std::uint16_t top, std::uint16_t bottom, std::uint16_t n) noexcept {
    if (cols_ == 0 || rows_ == 0 || top > bottom || bottom >= rows_ || n == 0) return;
    std::uint16_t h = static_cast<std::uint16_t>(bottom - top + 1), cnt = std::min(n, h);
    Cell* buf = active_buf();
    if (cnt < h) std::copy_backward(&buf[static_cast<std::size_t>(top) * cols_], &buf[static_cast<std::size_t>(top + h - cnt) * cols_], &buf[static_cast<std::size_t>(bottom + 1) * cols_]);
    clear_range(&buf[static_cast<std::size_t>(top) * cols_], static_cast<std::size_t>(cnt) * cols_);
}

void Grid::erase_in_display(std::uint16_t mode) noexcept {
    if (cols_ == 0 || rows_ == 0) return;
    pending_wrap_ = false;
    Cell* buf = active_buf();
    std::size_t total = static_cast<std::size_t>(cols_) * rows_, cur = static_cast<std::size_t>(cursor_row_) * cols_ + cursor_col_;
    if (mode == 0) clear_range(buf + cur, total - cur);
    else if (mode == 1) clear_range(buf, cur + 1);
    else if (mode == 2 || mode == 3) { clear_range(buf, total); if (mode == 3 && !alt_active_) { scrollback_len_ = scrollback_head_ = 0; viewport_offset_ = 0; } }
}

void Grid::erase_in_line(std::uint16_t mode) noexcept {
    if (cols_ == 0 || rows_ == 0) return;
    pending_wrap_ = false;
    Cell* row = &active_buf()[static_cast<std::size_t>(cursor_row_) * cols_];
    if (mode == 0) clear_range(row + cursor_col_, cols_ - cursor_col_);
    else if (mode == 1) clear_range(row, cursor_col_ + 1);
    else if (mode == 2) clear_range(row, cols_);
}

void Grid::insert_lines(std::uint16_t n) noexcept { if (cursor_row_ >= scroll_top_ && cursor_row_ <= scroll_bottom_) scroll_down(cursor_row_, scroll_bottom_, n); }
void Grid::delete_lines(std::uint16_t n) noexcept { if (cursor_row_ >= scroll_top_ && cursor_row_ <= scroll_bottom_) scroll_up(cursor_row_, scroll_bottom_, n); }
void Grid::insert_chars(std::uint16_t n) noexcept {
    if (cols_ == 0 || rows_ == 0 || n == 0) return;
    pending_wrap_ = false; std::uint16_t cnt = std::min<std::uint16_t>(n, static_cast<std::uint16_t>(cols_ - cursor_col_));
    Cell* row = &active_buf()[static_cast<std::size_t>(cursor_row_) * cols_];
    if (cursor_col_ + cnt < cols_) std::copy_backward(row + cursor_col_, row + cols_ - cnt, row + cols_);
    clear_range(row + cursor_col_, cnt);
}
void Grid::delete_chars(std::uint16_t n) noexcept {
    if (cols_ == 0 || rows_ == 0 || n == 0) return;
    pending_wrap_ = false; std::uint16_t cnt = std::min<std::uint16_t>(n, static_cast<std::uint16_t>(cols_ - cursor_col_));
    Cell* row = &active_buf()[static_cast<std::size_t>(cursor_row_) * cols_];
    if (cursor_col_ + cnt < cols_) std::copy(row + cursor_col_ + cnt, row + cols_, row + cursor_col_);
    clear_range(row + cols_ - cnt, cnt);
}
void Grid::erase_chars(std::uint16_t n) noexcept {
    if (cols_ == 0 || rows_ == 0 || n == 0) return;
    pending_wrap_ = false;
    clear_range(&active_buf()[static_cast<std::size_t>(cursor_row_) * cols_ + cursor_col_], std::min<std::uint16_t>(n, static_cast<std::uint16_t>(cols_ - cursor_col_)));
}
void Grid::apply_slot(const CursorSlot& s) noexcept {
    cursor_col_ = std::min<std::uint16_t>(s.col, static_cast<std::uint16_t>(cols_ - 1));
    cursor_row_ = std::min<std::uint16_t>(s.row, static_cast<std::uint16_t>(rows_ - 1));
    cur_attrs_ = s.attrs; cur_fg_ = s.fg; cur_bg_ = s.bg; pending_wrap_ = false;
}
void Grid::enter_alt_screen() noexcept {
    if (alt_active_ || cols_ == 0 || rows_ == 0) return;
    main_return_ = {cursor_col_, cursor_row_, cur_attrs_, cur_fg_, cur_bg_}; decsc_[1] = {}; alt_active_ = true; viewport_offset_ = 0;
    pending_wrap_ = false; scroll_top_ = 0; scroll_bottom_ = static_cast<std::uint16_t>(rows_ - 1); std::fill(alt_cells_.begin(), alt_cells_.end(), Cell{});
}
void Grid::leave_alt_screen() noexcept {
    if (!alt_active_ || cols_ == 0 || rows_ == 0) return;
    alt_active_ = false; scroll_top_ = 0; scroll_bottom_ = static_cast<std::uint16_t>(rows_ - 1); apply_slot(main_return_);
    if (viewport_offset_ > scrollback_len_) viewport_offset_ = scrollback_len_;
}
void Grid::save_cursor() noexcept { decsc_[alt_active_ ? 1 : 0] = {cursor_col_, cursor_row_, cur_attrs_, cur_fg_, cur_bg_}; }
void Grid::restore_cursor() noexcept { if (cols_ > 0 && rows_ > 0) apply_slot(decsc_[alt_active_ ? 1 : 0]); }
void Grid::scroll_view(std::int32_t delta) noexcept {
    if (alt_active_) { viewport_offset_ = 0; return; }
    std::int64_t next = static_cast<std::int64_t>(viewport_offset_) + delta;
    viewport_offset_ = next <= 0 ? 0u : (next >= scrollback_len_ ? std::uint32_t(scrollback_len_) : static_cast<std::uint32_t>(next));
}
const Cell& Grid::cell(std::uint16_t col, std::uint16_t row) const noexcept {
    static const Cell kEmpty{};
    return (col >= cols_ || row >= rows_) ? kEmpty : active_buf()[static_cast<std::size_t>(row) * cols_ + col];
}
const Cell* Grid::view_row(std::uint16_t row) const noexcept {
    if (row >= rows_ || cols_ == 0) return nullptr;
    if (alt_active_ || viewport_offset_ == 0) return &active_buf()[static_cast<std::size_t>(row) * cols_];
    std::uint32_t off = viewport_offset_ > scrollback_len_ ? scrollback_len_ : viewport_offset_;
    std::size_t idx = static_cast<std::size_t>(scrollback_len_) - off + row;
    if (idx < scrollback_len_) return &scrollback_[((static_cast<std::size_t>(scrollback_head_) + scrollback_cap_ - scrollback_len_ + idx) % scrollback_cap_) * cols_];
    return &main_cells_[(idx - scrollback_len_) * cols_];
}

} // namespace nexus::core::rescue
