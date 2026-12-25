#ifndef NEXUS_CORE_RESCUE_RESCUE_H
#define NEXUS_CORE_RESCUE_RESCUE_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "interface/interface.h"
#include "platform/platform.h"
#include "supervisor/supervisor.h"
#include "window/internal.h"
#include "window/window.h"

namespace nexus::core::rescue {

using nexus::core::platform::Code;

struct [[nodiscard]] Status { Code code = Code::ok; int os_error = 0; std::string what; bool ok() const noexcept { return code == Code::ok; } };

inline constexpr std::uint16_t kMaxCols = 512, kMaxRows = 256, kDefaultScrollback = 2000;
inline constexpr std::size_t kMaxOscBytes = 4096, kMaxCsiParams = 16;
inline constexpr std::uint8_t kBannerRows = 2;

namespace attr {
inline constexpr std::uint8_t bold = 1u << 0, dim = 1u << 1, underline = 1u << 2, blink = 1u << 3, inverse = 1u << 4;
} // namespace attr

struct Color { enum class Kind : std::uint8_t { default_fg = 0, default_bg, indexed, rgb }; Kind kind = Kind::default_fg; std::uint8_t index = 0, r = 0, g = 0, b = 0; };

inline constexpr bool operator==(const Color& a, const Color& b) noexcept {
    return a.kind == b.kind && a.index == b.index && a.r == b.r && a.g == b.g && a.b == b.b;
}
inline constexpr bool operator!=(const Color& a, const Color& b) noexcept { return !(a == b); }
inline constexpr Color default_fg() noexcept { return {Color::Kind::default_fg, 0, 0, 0, 0}; }
inline constexpr Color default_bg() noexcept { return {Color::Kind::default_bg, 0, 0, 0, 0}; }
inline constexpr Color indexed_color(std::uint8_t i) noexcept { return {Color::Kind::indexed, i, 0, 0, 0}; }
inline constexpr Color rgb_color(std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept { return {Color::Kind::rgb, 0, r, g, b}; }

struct Cell { std::uint32_t cp = U' '; Color fg = default_fg(), bg = default_bg(); std::uint8_t attrs = 0, width = 1; bool dirty = true; };
enum class Trigger : std::uint8_t { none = 0, chord, no_good_build, crash_loop };

struct BannerInfo {
    nexus::core::supervisor::Phase phase = nexus::core::supervisor::Phase::rescue;
    std::uint32_t crash_count = 0, restart_budget = 0, shun_count = 0;
    bool no_good_build = false, crash_loop = false;
    std::uint32_t opening_s = 0;  // the application opens its store, for so many seconds: no fault, and no rescue
    char reason[160]{}, active_build[64]{}, last_good_build[64]{}, chord_hint[48]{"Ctrl+Alt+Shift+Esc"};
};

enum class KeyCode : std::uint16_t {
    unknown = 0, enter, tab, backspace, escape, up, down, left, right, home, end,
    page_up, page_down, ins, del, f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12
};
struct KeyEvent { KeyCode code = KeyCode::unknown; std::uint32_t modifiers = 0, cp = 0; bool repeated = false; };
enum class VtState : std::uint8_t { ground = 0, escape, escape_intermediate, csi_entry, csi_param, csi_intermediate, csi_ignore, osc_string, osc_escape, dcs_ignore };

struct Utf8Decoder { std::uint32_t cp = 0, min_cp = 0; std::uint8_t need = 0; void reset() noexcept { cp = 0; min_cp = 0; need = 0; } bool feed(std::uint8_t byte, std::uint32_t& out_cp) noexcept; };

class Grid {
public: Status init(std::uint16_t cols, std::uint16_t rows, std::uint16_t scrollback_cap = kDefaultScrollback);
    Status resize(std::uint16_t new_cols, std::uint16_t new_rows);
    void reset() noexcept;
    void put_cp(std::uint32_t cp) noexcept; void newline() noexcept; void reverse_index() noexcept;
    void carriage_return() noexcept; void backspace() noexcept; void tab() noexcept;
    void move_cursor(std::int32_t row, std::int32_t col, bool clamp_to_region = false) noexcept;
    void move_cursor_rel(std::int32_t drow, std::int32_t dcol) noexcept;
    void set_scroll_region(std::uint16_t top, std::uint16_t bottom) noexcept;
    void scroll_up(std::uint16_t top, std::uint16_t bottom, std::uint16_t n) noexcept;
    void scroll_down(std::uint16_t top, std::uint16_t bottom, std::uint16_t n) noexcept;
    void erase_in_display(std::uint16_t mode) noexcept; void erase_in_line(std::uint16_t mode) noexcept;
    void insert_lines(std::uint16_t n) noexcept; void delete_lines(std::uint16_t n) noexcept;
    void insert_chars(std::uint16_t n) noexcept; void delete_chars(std::uint16_t n) noexcept; void erase_chars(std::uint16_t n) noexcept;
    void enter_alt_screen() noexcept; void leave_alt_screen() noexcept; void save_cursor() noexcept; void restore_cursor() noexcept;
    void scroll_view(std::int32_t delta) noexcept;
    const Cell& cell(std::uint16_t col, std::uint16_t row) const noexcept;
    const Cell* view_row(std::uint16_t row) const noexcept;

    std::uint16_t cols() const noexcept { return cols_; } std::uint16_t rows() const noexcept { return rows_; }
    std::uint16_t cursor_col() const noexcept { return cursor_col_; } std::uint16_t cursor_row() const noexcept { return cursor_row_; }
    std::uint16_t scroll_top() const noexcept { return scroll_top_; } std::uint16_t scroll_bottom() const noexcept { return scroll_bottom_; }
    std::uint16_t scrollback_len() const noexcept { return scrollback_len_; } std::uint32_t viewport_offset() const noexcept { return viewport_offset_; }
    bool cursor_visible() const noexcept { return cursor_visible_; } bool alt_active() const noexcept { return alt_active_; } bool pending_wrap() const noexcept { return pending_wrap_; }
    bool autowrap() const noexcept { return autowrap_; } bool origin_mode() const noexcept { return origin_mode_; }
    Color cur_fg() const noexcept { return cur_fg_; } Color cur_bg() const noexcept { return cur_bg_; } std::uint8_t cur_attrs() const noexcept { return cur_attrs_; }
    void set_cur_fg(Color c) noexcept { cur_fg_ = c; } void set_cur_bg(Color c) noexcept { cur_bg_ = c; }
    void set_cur_attrs(std::uint8_t a) noexcept { cur_attrs_ = a; } void set_cursor_visible(bool v) noexcept { cursor_visible_ = v; }
    void set_autowrap(bool v) noexcept { autowrap_ = v; } void set_origin_mode(bool v) noexcept { origin_mode_ = v; }

private: struct CursorSlot { std::uint16_t col = 0, row = 0; std::uint8_t attrs = 0; Color fg = default_fg(), bg = default_bg(); };
    Cell* active_buf() noexcept { return alt_active_ ? alt_cells_.data() : main_cells_.data(); }
    const Cell* active_buf() const noexcept { return alt_active_ ? alt_cells_.data() : main_cells_.data(); }
    void clear_range(Cell* dst, std::size_t count) noexcept;
    void push_scrollback_row(const Cell* row_ptr) noexcept;
    void apply_slot(const CursorSlot& s) noexcept;

    std::uint16_t cols_ = 0, rows_ = 0, scrollback_cap_ = 0, scrollback_head_ = 0, scrollback_len_ = 0;
    std::uint16_t scroll_top_ = 0, scroll_bottom_ = 0, cursor_col_ = 0, cursor_row_ = 0;
    std::uint32_t viewport_offset_ = 0;
    bool cursor_visible_ = true, pending_wrap_ = false, alt_active_ = false, autowrap_ = true, origin_mode_ = false;
    std::uint8_t cur_attrs_ = 0;
    Color cur_fg_ = default_fg(), cur_bg_ = default_bg();
    CursorSlot decsc_[2]{}, main_return_{};
    std::vector<Cell> main_cells_, alt_cells_, scrollback_;
};

class VtParser {
public: void reset() noexcept;
    void feed(Grid& grid, const std::uint8_t* data, std::size_t len) noexcept;
    VtState state() const noexcept { return state_; }
    std::size_t osc_len() const noexcept { return osc_len_; }
    bool osc_overflow() const noexcept { return osc_overflow_; }
    std::uint64_t osc_truncated_count() const noexcept { return osc_truncated_count_; }
    std::uint64_t bytes_fed() const noexcept { return bytes_fed_; }

private: void clear_csi() noexcept; void dispatch_esc(Grid& grid, std::uint8_t ch) noexcept; void dispatch_csi(Grid& grid, std::uint8_t ch) noexcept;
    void dispatch_sgr(Grid& grid) noexcept; void dispatch_private_mode(Grid& grid, bool enable) noexcept;
    std::uint32_t param_or(std::size_t idx, std::uint32_t fallback) const noexcept;
    VtState state_ = VtState::ground; Utf8Decoder utf8_{}; std::uint32_t params_[kMaxCsiParams]{}; bool has_param_[kMaxCsiParams]{};
    std::uint8_t param_count_ = 0, intermediates_[4]{}, intermediate_count_ = 0;
    bool csi_private_ = false, subparam_skip_ = false, osc_overflow_ = false;
    char osc_buf_[kMaxOscBytes]{}; std::size_t osc_len_ = 0; std::uint64_t osc_truncated_count_ = 0, bytes_fed_ = 0;
};

struct RenderTarget {
    enum class PixelFormat : std::uint8_t { rgba8 = 0, bgra8 = 1 };
    std::uint8_t* pixels = nullptr;
    std::uint32_t width_px = 0, height_px = 0, stride_bytes = 0;
    std::uint8_t scale = 1;
    PixelFormat format = PixelFormat::bgra8;
};

struct FrameLayout {
    std::uint8_t scale = 1;
    std::uint16_t cell_w_px = 8, cell_h_px = 16, total_cols = 0, total_rows = 0, banner_rows = 0, pty_rows = 0;
};

struct TraceStep {
    const char* action = "Init";
    bool active = false, alt_screen = false, pty_open = false, good_build_ready = true, pending_wrap = false;
    Trigger trigger = Trigger::none;
    std::uint32_t scrollback = 0, view_offset = 0;
    std::uint16_t cursor_row = 0, cursor_col = 0, rows = 0, cols = 0;
    std::uint8_t osc_state = 0;
    std::size_t osc_bytes = 0;
};

using Observer = void (*)(const TraceStep&, void* user);
struct InputResult { bool toggled = false, consumed = false; std::size_t bytes_written = 0, text_consumed = 0; };

class RescueSession {
public: Status init(std::uint16_t cols, std::uint16_t rows, std::uint16_t scrollback_cap = kDefaultScrollback, Observer obs = nullptr, void* user = nullptr);
    void sync_supervisor(const nexus::core::supervisor::StatusSnapshot& snap, std::uint32_t restart_budget = 0) noexcept;
    void activate_chord() noexcept;
    void mark_good_build_ready(bool ready) noexcept;
    void app_recovered() noexcept { mark_good_build_ready(true); }
    Status try_return_to_app() noexcept;
    Status on_input(const nexus::core::interface::Input& input, const nexus::core::interface::RescueChord& chord,
                    std::uint8_t* pty_out, std::size_t pty_cap, InputResult& result, std::size_t text_offset = 0) noexcept;
    void feed_pty(const std::uint8_t* data, std::size_t len) noexcept;
    Status resize(std::uint16_t cols, std::uint16_t rows) noexcept;
    void scroll_view(std::int32_t delta) noexcept;
    Status render(const RenderTarget& target) const noexcept;
    void set_fault_mode(std::uint8_t fault_id) noexcept { fault_mode_ = fault_id; }

    bool active() const noexcept { return active_; } bool pty_open() const noexcept { return pty_open_; }
    bool good_build_ready() const noexcept { return good_build_ready_; } Trigger trigger() const noexcept { return trigger_; }
    const Grid& grid() const noexcept { return grid_; } const VtParser& parser() const noexcept { return parser_; }
    const BannerInfo& banner() const noexcept { return banner_; }
private: void emit(const char* action) const noexcept;
    bool active_ = false, pty_open_ = false, good_build_ready_ = true; Trigger trigger_ = Trigger::none; std::uint8_t fault_mode_ = 0;
    Grid grid_{}; VtParser parser_{}; BannerInfo banner_{}; Observer obs_ = nullptr; void* obs_user_ = nullptr;
};

std::uint32_t resolve_rgb(const Color& c, bool is_fg) noexcept;
FrameLayout compute_layout(std::uint32_t width_px, std::uint32_t height_px, std::uint8_t scale) noexcept;
BannerInfo banner_from_snapshot(const nexus::core::supervisor::StatusSnapshot& snap, std::uint32_t restart_budget = 0) noexcept;
void format_banner_lines(const BannerInfo& info, std::uint16_t cols, char (&line0)[kMaxCols + 1], char (&line1)[kMaxCols + 1]) noexcept;
Status render_frame(const Grid& grid, const BannerInfo& banner, const RenderTarget& target, bool show_cursor = true) noexcept;
std::size_t encode_key(const KeyEvent& ev, std::uint8_t* out, std::size_t out_cap) noexcept;
std::size_t encode_paste(const std::uint8_t* data, std::size_t len, bool bracketed, std::uint8_t* out, std::size_t out_cap) noexcept;

class DisplayRuntime {
public: platform::Status open(const window::WindowOptions& opts, std::uint32_t restart_budget = 3,
                          std::unique_ptr<window::BackendHost> host = nullptr);
    void close() noexcept;
    platform::Status step_frame(supervisor::Supervisor& sup, interface::FrameTick& out_tick);
    platform::Status route_next_input(bool& out_had_event, interface::Message& out_app_msg,
                                      window::OwnerId& out_target, std::vector<std::uint8_t>& out_pty_bytes);
    platform::Status recover_to_app(window::OwnerId recovered_owner);
    void feed_pty(const std::uint8_t* data, std::size_t len) noexcept { session_.feed_pty(data, len); }
    window::Presenter& presenter() noexcept { return presenter_; } const window::Presenter& presenter() const noexcept { return presenter_; }
    RescueSession& rescue() noexcept { return session_; } const RescueSession& rescue() const noexcept { return session_; }
private: window::Presenter presenter_; RescueSession session_; std::vector<std::uint8_t> rescue_rgba_;
    std::uint32_t rescue_w_ = 640, rescue_h_ = 360, restart_budget_ = 3; std::uint8_t scale_ = 1; interface::RescueChord chord_{};
    bool notice_ = false;  // the view shows a start that waits (a store that opens, an open refused): it goes by itself
};

} // namespace nexus::core::rescue

#endif
