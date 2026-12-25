#include "rescue/rescue.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "vendor/rescue_font/rescue_font.h"

namespace nexus::core::rescue {

namespace {

constexpr std::uint32_t kDefaultFg = 0xE6EDF3u, kDefaultBg = 0x0D1117u;
constexpr std::uint32_t kBanFg0 = 0xFFF5F5u, kBanBg0 = 0x6E1B24u, kBanFg1 = 0xFFE3B8u, kBanBg1 = 0x3D151Au;
constexpr std::uint32_t kAnsi16[16] = {0x1C2128u, 0xF47067u, 0x57AB5Au, 0xC69026u, 0x539BF5u, 0xB083F0u, 0x39C5CFu, 0xACBAC7u, 0x636E7Bu, 0xFF938Au, 0x6BC46Du, 0xE3B341u, 0x6CB6FFu, 0xDCBDFEu, 0x56D4DDu, 0xFFFFFFu};
struct KeySymEntry { std::uint32_t sym; KeyCode code; };
constexpr KeySymEntry kKeySyms[] = {
    {10, KeyCode::enter}, {13, KeyCode::enter}, {0xFF0Du, KeyCode::enter}, {9, KeyCode::tab}, {0xFF09u, KeyCode::tab}, {8, KeyCode::backspace}, {127, KeyCode::backspace}, {0xFF08u, KeyCode::backspace},
    {27, KeyCode::escape}, {0xFF1Bu, KeyCode::escape}, {0xFF51u, KeyCode::left}, {0xFF52u, KeyCode::up}, {0xFF53u, KeyCode::right}, {0xFF54u, KeyCode::down}, {0xFF50u, KeyCode::home}, {0xFF57u, KeyCode::end},
    {0xFF55u, KeyCode::page_up}, {0xFF56u, KeyCode::page_down}, {0xFF63u, KeyCode::ins}, {0xFFFFu, KeyCode::del}, {0xFFBEu, KeyCode::f1}, {0xFFBFu, KeyCode::f2}, {0xFFC0u, KeyCode::f3}, {0xFFC1u, KeyCode::f4},
    {0xFFC2u, KeyCode::f5}, {0xFFC3u, KeyCode::f6}, {0xFFC4u, KeyCode::f7}, {0xFFC5u, KeyCode::f8}, {0xFFC6u, KeyCode::f9}, {0xFFC7u, KeyCode::f10}, {0xFFC8u, KeyCode::f11}, {0xFFC9u, KeyCode::f12},
    // AppKit's function keys (NSUpArrowFunctionKey and on), as macOS gives them in charactersIgnoringModifiers.
    {0xF700u, KeyCode::up},
    {0xF701u, KeyCode::down},
    {0xF702u, KeyCode::left},
    {0xF703u, KeyCode::right},
    {0xF704u, KeyCode::f1},
    {0xF705u, KeyCode::f2},
    {0xF706u, KeyCode::f3},
    {0xF707u, KeyCode::f4},
    {0xF708u, KeyCode::f5},
    {0xF709u, KeyCode::f6},
    {0xF70Au, KeyCode::f7},
    {0xF70Bu, KeyCode::f8},
    {0xF70Cu, KeyCode::f9},
    {0xF70Du, KeyCode::f10},
    {0xF70Eu, KeyCode::f11},
    {0xF70Fu, KeyCode::f12},
    {0xF727u, KeyCode::ins},
    {0xF728u, KeyCode::del},
    {0xF729u, KeyCode::home},
    {0xF72Bu, KeyCode::end},
    {0xF72Cu, KeyCode::page_up},
    {0xF72Du, KeyCode::page_down}};

// The text a key's own key-down already typed: Enter, Tab, a newline, or one of AppKit's function keys (the private
// use code points U+F700 to U+F8FF), which macOS also sends as text. Dropped from the text event, so nothing is typed
// twice and no arrow types garbage. A paste (more than one character) is not dropped.
bool text_of_a_typed_key(const std::string& text) {
    if (text == "\r" || text == "\n" || text == "\t") {
        return true;
    }
    if (text.size() != 3) {
        return false;
    }
    const auto* b = reinterpret_cast<const unsigned char*>(text.data());
    const std::uint32_t cp = ((b[0] & 0x0Fu) << 12) | ((b[1] & 0x3Fu) << 6) | (b[2] & 0x3Fu);
    return (b[0] & 0xF0u) == 0xE0u && cp >= 0xF700u && cp <= 0xF8FFu;
}
struct KeySeqEntry { KeyCode code; char kind; char letter; const char* num; };
constexpr KeySeqEntry kKeySeqs[] = {
    {KeyCode::up, 'L', 'A', nullptr}, {KeyCode::down, 'L', 'B', nullptr}, {KeyCode::right, 'L', 'C', nullptr}, {KeyCode::left, 'L', 'D', nullptr}, {KeyCode::home, 'L', 'H', nullptr}, {KeyCode::end, 'L', 'F', nullptr},
    {KeyCode::f1, 'L', 'P', nullptr}, {KeyCode::f2, 'L', 'Q', nullptr}, {KeyCode::f3, 'L', 'R', nullptr}, {KeyCode::f4, 'L', 'S', nullptr}, {KeyCode::ins, '~', 0, "2"}, {KeyCode::del, '~', 0, "3"},
    {KeyCode::page_up, '~', 0, "5"}, {KeyCode::page_down, '~', 0, "6"}, {KeyCode::f5, '~', 0, "15"}, {KeyCode::f6, '~', 0, "17"}, {KeyCode::f7, '~', 0, "18"}, {KeyCode::f8, '~', 0, "19"},
    {KeyCode::f9, '~', 0, "20"}, {KeyCode::f10, '~', 0, "21"}, {KeyCode::f11, '~', 0, "23"}, {KeyCode::f12, '~', 0, "24"}};

void copy_cstr(char* dst, std::size_t cap, const char* src) noexcept {
    if (cap == 0) return;
    std::size_t n = src ? std::min(std::strlen(src), cap - 1) : 0; if (n > 0) std::memcpy(dst, src, n); dst[n] = '\0';
}

const char* phase_label(nexus::core::supervisor::Phase p) noexcept {
    using P = nexus::core::supervisor::Phase;
    switch (p) {
    case P::stopped: return "stopped"; case P::running: return "running"; case P::checking: return "checking";
    case P::ready_to_switch: return "ready_to_switch"; case P::probation: return "probation";
    case P::rollback_pending: return "rollback_pending"; case P::restarting_last_good: return "restarting_last_good"; case P::rescue: return "rescue";
    case P::refused: return "refused";
    }
    return "unknown";
}

void write_px(std::uint8_t* p, RenderTarget::PixelFormat fmt, std::uint32_t rgb) noexcept {
    std::uint8_t r = static_cast<std::uint8_t>(rgb >> 16u), g = static_cast<std::uint8_t>(rgb >> 8u), b = static_cast<std::uint8_t>(rgb);
    switch (fmt) {
    case RenderTarget::PixelFormat::rgba8: p[0] = r; p[1] = g; p[2] = b; p[3] = 0xFFu; break;
    case RenderTarget::PixelFormat::bgra8: p[0] = b; p[1] = g; p[2] = r; p[3] = 0xFFu; break;
    }
}

void blit_cell(const RenderTarget& t, std::uint16_t px, std::uint16_t py, std::uint8_t sc,
               std::uint32_t cp, std::uint32_t fg, std::uint32_t bg, std::uint8_t attrs) noexcept {
    const std::uint8_t* g = nexus_rescue_glyph_8x16(cp);
    if ((attrs & attr::inverse) != 0) std::swap(fg, bg);
    if ((attrs & attr::dim) != 0) fg = (((fg >> 16u) & 0xFFu) * 2u / 3u) << 16u | (((fg >> 8u) & 0xFFu) * 2u / 3u) << 8u | ((fg & 0xFFu) * 2u / 3u);
    for (std::uint32_t gy = 0; gy < NEXUS_RESCUE_FONT_HEIGHT; ++gy) {
        std::uint8_t bits = ((attrs & attr::underline) != 0 && gy == NEXUS_RESCUE_FONT_HEIGHT - 1u) ? std::uint8_t(0xFFu) : g[gy];
        for (std::uint32_t sy = 0; sy < sc; ++sy) {
            std::uint32_t y = py + gy * sc + sy;
            if (y >= t.height_px) break;
            std::uint8_t* row = t.pixels + static_cast<std::size_t>(y) * t.stride_bytes;
            for (std::uint32_t gx = 0; gx < NEXUS_RESCUE_FONT_WIDTH; ++gx) {
                bool on = (bits & (0x80u >> gx)) != 0 || ((attrs & attr::bold) != 0 && gx > 0 && (bits & (0x80u >> (gx - 1u))) != 0);
                for (std::uint32_t sx = 0; sx < sc; ++sx)
                    if (std::uint32_t x = px + gx * sc + sx; x < t.width_px) write_px(row + static_cast<std::size_t>(x) * 4u, t.format, on ? fg : bg);
            }
        }
    }
}

bool append_bytes(std::uint8_t* out, std::size_t cap, std::size_t& pos, const void* src, std::size_t len) noexcept {
    if (!out || pos + len > cap) return false;
    std::memcpy(out + pos, src, len); pos += len; return true;
}

std::uint8_t xterm_mod(std::uint32_t mods) noexcept {
    using namespace nexus::core::interface::mod;
    return static_cast<std::uint8_t>(1u + ((mods & shift) ? 1u : 0u) + ((mods & alt) ? 2u : 0u) + ((mods & control) ? 4u : 0u));
}

KeyCode map_keysym(std::uint32_t sym) noexcept { for (const auto& e : kKeySyms) if (e.sym == sym) return e.code; return KeyCode::unknown; }

} // namespace

std::uint32_t resolve_rgb(const Color& c, bool is_fg) noexcept {
    switch (c.kind) {
    case Color::Kind::default_fg: case Color::Kind::default_bg: return is_fg ? kDefaultFg : kDefaultBg;
    case Color::Kind::rgb: return (std::uint32_t(c.r) << 16u) | (std::uint32_t(c.g) << 8u) | c.b;
    case Color::Kind::indexed:
        if (c.index < 16u) return kAnsi16[c.index];
        if (c.index < 232u) {
            static constexpr std::uint8_t kCube[6] = {0, 95, 135, 175, 215, 255};
            std::uint8_t i = static_cast<std::uint8_t>(c.index - 16u);
            return (std::uint32_t(kCube[i / 36u]) << 16u) | (std::uint32_t(kCube[(i / 6u) % 6u]) << 8u) | kCube[i % 6u];
        }
        std::uint32_t v = 8u + (c.index - 232u) * 10u; return (v << 16u) | (v << 8u) | v;
    }
    return is_fg ? kDefaultFg : kDefaultBg;
}

FrameLayout compute_layout(std::uint32_t width_px, std::uint32_t height_px, std::uint8_t scale) noexcept {
    std::uint8_t sc = scale < 1 ? std::uint8_t(1) : (scale > 4 ? std::uint8_t(4) : scale);
    std::uint16_t cw = static_cast<std::uint16_t>(NEXUS_RESCUE_FONT_WIDTH * sc), ch = static_cast<std::uint16_t>(NEXUS_RESCUE_FONT_HEIGHT * sc);
    std::uint16_t tc = static_cast<std::uint16_t>(std::min<std::uint32_t>(width_px / cw, kMaxCols));
    std::uint16_t tr = static_cast<std::uint16_t>(std::min<std::uint32_t>(height_px / ch, kMaxRows));
    std::uint16_t br = tr > kBannerRows ? std::uint16_t(kBannerRows) : tr;
    return {sc, cw, ch, tc, tr, br, static_cast<std::uint16_t>(tr - br)};
}

BannerInfo banner_from_snapshot(const nexus::core::supervisor::StatusSnapshot& snap, std::uint32_t restart_budget) noexcept {
    BannerInfo b{};
    b.opening_s = static_cast<std::uint32_t>(snap.opening_ms / 1000);
    b.phase = snap.phase; b.crash_count = static_cast<std::uint32_t>(snap.lg_crashes_in_window);
    b.restart_budget = restart_budget; b.shun_count = static_cast<std::uint32_t>(snap.shun_count);
    b.no_good_build = snap.last_good.empty(); b.crash_loop = snap.phase == nexus::core::supervisor::Phase::rescue && !snap.last_good.empty();
    copy_cstr(b.reason, sizeof(b.reason), snap.rescue_reason.empty() ? phase_label(snap.phase) : snap.rescue_reason.c_str());
    copy_cstr(b.active_build, sizeof(b.active_build), !snap.rescue_build.empty() ? snap.rescue_build.c_str() : (!snap.candidate.empty() ? snap.candidate.c_str() : "none"));
    copy_cstr(b.last_good_build, sizeof(b.last_good_build), snap.last_good.empty() ? "none" : snap.last_good.c_str());
    return b;
}

void format_banner_lines(const BannerInfo& info, std::uint16_t cols, char (&l0)[kMaxCols + 1], char (&l1)[kMaxCols + 1]) noexcept {
    const char* act = info.active_build[0] ? info.active_build : "none", *lg = info.last_good_build[0] ? info.last_good_build : "none";
    const char* rsn = info.reason[0] ? info.reason : phase_label(info.phase), *tag = info.no_good_build ? "NO-GOOD-BUILD" : (info.crash_loop ? "CRASH-LOOP" : "MANUAL");
    std::snprintf(l0, sizeof(l0), "RESCUE [%s|%s] build:%s crashes:%u/%u shun:%u", phase_label(info.phase), tag, act, info.crash_count, info.restart_budget, info.shun_count);
    std::snprintf(l1, sizeof(l1), "reason:%s | last-good:%s | cmds: status logs rollback last-good | %s", rsn, lg, info.chord_hint[0] ? info.chord_hint : "Ctrl+Alt+Shift+Esc");
    if (info.opening_s != 0) {
        std::snprintf(l0, sizeof(l0), "Nexus is opening: %u s so far.", info.opening_s);
        std::snprintf(l1, sizeof(l1), "It reads what it keeps. The first start after an update takes longest; the window comes by itself.");
    }
    std::uint16_t lim = cols <= kMaxCols ? cols : kMaxCols;
    char* lines[2] = {l0, l1};
    for (char* b : lines) { std::size_t n = std::strlen(b); if (n < lim) std::memset(b + n, ' ', lim - n); b[lim] = '\0'; }
}

Status render_frame(const Grid& grid, const BannerInfo& banner, const RenderTarget& target, bool show_cursor) noexcept {
    if (!target.pixels || target.width_px == 0 || target.height_px == 0) return {Code::invalid, 0, "render_frame: null target"};
    if (target.stride_bytes < target.width_px * 4u) return {Code::invalid, 0, "render_frame: bad stride"};
    FrameLayout ly = compute_layout(target.width_px, target.height_px, target.scale);
    if (ly.total_cols == 0 || ly.total_rows == 0) return {Code::invalid, 0, "render_frame: target below 1 cell"};
    for (std::uint32_t y = 0; y < target.height_px; ++y)
        for (std::uint32_t x = 0; x < target.width_px; ++x)
            write_px(target.pixels + static_cast<std::size_t>(y) * target.stride_bytes + static_cast<std::size_t>(x) * 4u, target.format, kDefaultBg);
    char l0[kMaxCols + 1]{}, l1[kMaxCols + 1]{};
    format_banner_lines(banner, ly.total_cols, l0, l1);
    for (std::uint16_t r = 0; r < ly.banner_rows; ++r) {
        const char* s = (r == 0) ? l0 : l1;
        for (std::uint16_t c = 0; c < ly.total_cols; ++c)
            blit_cell(target, static_cast<std::uint16_t>(c * ly.cell_w_px), static_cast<std::uint16_t>(r * ly.cell_h_px),
                      ly.scale, static_cast<std::uint8_t>(s[c]), r == 0 ? kBanFg0 : kBanFg1, r == 0 ? kBanBg0 : kBanBg1, r == 0 ? attr::bold : std::uint8_t(0));
    }
    std::uint16_t dr = std::min(ly.pty_rows, grid.rows()), dc = std::min(ly.total_cols, grid.cols());
    for (std::uint16_t r = 0; r < dr; ++r) {
        const Cell* row = grid.view_row(r);
        if (!row) continue;
        std::uint16_t py = static_cast<std::uint16_t>((ly.banner_rows + r) * ly.cell_h_px);
        for (std::uint16_t c = 0; c < dc; ++c) {
            std::uint8_t a = row[c].attrs;
            if (show_cursor && grid.cursor_visible() && grid.viewport_offset() == 0 && r == grid.cursor_row() && c == grid.cursor_col()) a ^= attr::inverse;
            blit_cell(target, static_cast<std::uint16_t>(c * ly.cell_w_px), py, ly.scale, row[c].cp, resolve_rgb(row[c].fg, true), resolve_rgb(row[c].bg, false), a);
        }
    }
    return {};
}

std::size_t encode_key(const KeyEvent& ev, std::uint8_t* out, std::size_t out_cap) noexcept {
    if (!out || out_cap == 0) return 0;
    using namespace nexus::core::interface::mod;
    std::uint8_t tmp[16]{};
    std::size_t pos = 0, tcap = sizeof(tmp);
    auto finish = [&]() noexcept -> std::size_t {
        if (pos == 0 || pos > out_cap) return 0;
        std::memcpy(out, tmp, pos); return pos;
    };
    if (ev.code == KeyCode::enter || ev.code == KeyCode::tab || ev.code == KeyCode::escape) {
        std::uint8_t ch = ev.code == KeyCode::enter ? std::uint8_t('\r') : (ev.code == KeyCode::tab ? std::uint8_t('\t') : std::uint8_t(0x1Bu));
        (void)append_bytes(tmp, tcap, pos, &ch, 1); return finish();
    }
    if (ev.code == KeyCode::backspace) { std::uint8_t s[2] = {0x1Bu, 0x7Fu}; (void)append_bytes(tmp, tcap, pos, (ev.modifiers & alt) ? s : s + 1, (ev.modifiers & alt) ? 2 : 1); return finish(); }
    for (const auto& k : kKeySeqs) {
        if (k.code == ev.code) {
            char buf[16]{}; std::uint8_t m = xterm_mod(ev.modifiers);
            int n = (k.kind == '~') ? (m > 1 ? std::snprintf(buf, sizeof(buf), "\x1b[%s;%u~", k.num, m) : std::snprintf(buf, sizeof(buf), "\x1b[%s~", k.num))
                                    : (m > 1 ? std::snprintf(buf, sizeof(buf), "\x1b[1;%u%c", m, k.letter) : std::snprintf(buf, sizeof(buf), "\x1b[%c", k.letter));
            if (n > 0) (void)append_bytes(tmp, tcap, pos, buf, static_cast<std::size_t>(n));
            return finish();
        }
    }
    if (ev.cp == 0 || ev.cp > 0x10FFFFu) return 0;
    if ((ev.modifiers & alt) != 0) (void)append_bytes(tmp, tcap, pos, "\x1b", 1);
    if ((ev.modifiers & control) != 0 && ((ev.cp >= 'a' && ev.cp <= 'z') || (ev.cp >= '@' && ev.cp <= '_'))) {
        std::uint8_t c = static_cast<std::uint8_t>(ev.cp >= 'a' ? ev.cp - 'a' + 1u : ev.cp - '@');
        (void)append_bytes(tmp, tcap, pos, &c, 1); return finish();
    }
    std::uint8_t u[4]{}; std::size_t n = 1;
    if (ev.cp < 0x80u) u[0] = static_cast<std::uint8_t>(ev.cp);
    else {
        n = ev.cp < 0x800u ? 2u : (ev.cp < 0x10000u ? 3u : 4u);
        for (std::size_t i = n; i-- > 1u;) u[i] = static_cast<std::uint8_t>(0x80u | ((ev.cp >> (6u * (n - 1u - i))) & 0x3Fu));
        u[0] = static_cast<std::uint8_t>(((0xF0u << (4u - n)) & 0xFFu) | (ev.cp >> (6u * (n - 1u))));
    }
    (void)append_bytes(tmp, tcap, pos, u, n);
    return finish();
}

namespace {
std::size_t sanitize_paste_slice(const std::uint8_t* src, std::size_t len, std::uint8_t* dst, std::size_t cap, std::size_t& consumed) noexcept {
    consumed = 0; std::size_t w = 0; int u8_rem = 0;
    while (consumed < len) {
        const std::size_t rem = len - consumed;
        const std::uint8_t b = src[consumed];
        if (b == 0x1Bu) {
            if (rem >= 6 && std::memcmp(src + consumed, "\x1b[201~", 6) == 0) { consumed += 6; u8_rem = 0; continue; }
            ++consumed; u8_rem = 0; continue;
        }
        if (u8_rem == 0 && b == 0xC2u && rem >= 2 && src[consumed + 1] >= 0x80u && src[consumed + 1] <= 0x9Fu) {
            if (src[consumed + 1] == 0x9Bu && rem >= 6 && std::memcmp(src + consumed + 2, "201~", 4) == 0) { consumed += 6; continue; }
            consumed += 2; continue;
        }
        if (u8_rem == 0 && b == 0x9Bu) {
            if (rem >= 5 && std::memcmp(src + consumed + 1, "201~", 4) == 0) { consumed += 5; continue; }
            ++consumed; continue;
        }
        if (u8_rem > 0) u8_rem = ((b & 0xC0u) == 0x80u) ? (u8_rem - 1) : 0;
        else if (b >= 0x80u) {
            if (b >= 0xC2u && b <= 0xDFu) u8_rem = 1; else if (b >= 0xE0u && b <= 0xEFu) u8_rem = 2;
            else if (b >= 0xF0u && b <= 0xF4u) u8_rem = 3; else if (b < 0xA0u) { ++consumed; continue; }
        }
        if ((b < 0x20u && b != '\t' && b != '\n' && b != '\r') || b == 0x7Fu) { ++consumed; u8_rem = 0; continue; }
        if (w >= cap) break;
        dst[w++] = b; ++consumed;
    }
    return w;
}
}  // namespace

std::size_t encode_paste(const std::uint8_t* data, std::size_t len, bool bracketed, std::uint8_t* out, std::size_t out_cap) noexcept {
    if (!out || out_cap == 0 || (!data && len > 0)) return 0;
    const std::size_t wrap = bracketed ? 6u : 0u;
    if (out_cap < wrap * 2u) return 0;
    std::size_t pos = 0, consumed = 0;
    if (bracketed && !append_bytes(out, out_cap, pos, "\x1b[200~", 6)) return 0;
    if (len > 0) {
        pos += sanitize_paste_slice(data, len, out + pos, out_cap - pos - wrap, consumed);
        if (consumed < len) { std::memset(out, 0, pos); return 0; }
    }
    if (bracketed && !append_bytes(out, out_cap, pos, "\x1b[201~", 6)) { std::memset(out, 0, pos); return 0; }
    return pos;
}

void RescueSession::emit(const char* action) const noexcept {
    if (!obs_) return;
    std::uint8_t osc = parser_.osc_overflow() ? std::uint8_t(2u) : (parser_.state() == VtState::osc_string || parser_.state() == VtState::osc_escape ? std::uint8_t(1u) : std::uint8_t(0u));
    obs_({action, active_, grid_.alt_active(), pty_open_, good_build_ready_, grid_.pending_wrap(), trigger_, grid_.scrollback_len(),
          grid_.viewport_offset(), grid_.cursor_row(), grid_.cursor_col(), grid_.rows(), grid_.cols(), osc, parser_.osc_len()}, obs_user_);
}

Status RescueSession::init(std::uint16_t cols, std::uint16_t rows, std::uint16_t scrollback_cap, Observer obs, void* user) {
    obs_ = obs; obs_user_ = user; active_ = pty_open_ = false; good_build_ready_ = true; trigger_ = Trigger::none;
    fault_mode_ = 0; parser_.reset(); banner_ = BannerInfo{};
    Status s = grid_.init(cols, rows, scrollback_cap);
    if (!s.ok()) return s;
    emit("Init"); return {};
}

void RescueSession::sync_supervisor(const nexus::core::supervisor::StatusSnapshot& snap, std::uint32_t restart_budget) noexcept {
    banner_ = banner_from_snapshot(snap, restart_budget);
    if (snap.phase == nexus::core::supervisor::Phase::rescue || snap.phase == nexus::core::supervisor::Phase::refused) {
        active_ = pty_open_ = true; good_build_ready_ = false;
        trigger_ = snap.last_good.empty() ? Trigger::no_good_build : Trigger::crash_loop;
        emit(trigger_ == Trigger::no_good_build ? "ActivateNoGoodBuild" : "ActivateCrashLoop");
    } else if ((snap.phase == nexus::core::supervisor::Phase::running || snap.phase == nexus::core::supervisor::Phase::probation) && !good_build_ready_) {
        good_build_ready_ = true; emit("AppRecovered");
    }
}

void RescueSession::activate_chord() noexcept { if (!active_) { active_ = pty_open_ = true; trigger_ = Trigger::chord; emit("ActivateByChord"); } }
void RescueSession::mark_good_build_ready(bool ready) noexcept { good_build_ready_ = ready; if (ready) emit("AppRecovered"); }

Status RescueSession::try_return_to_app() noexcept {
    if (!active_) return {};
    if (!good_build_ready_ && fault_mode_ != 1) return {Code::invalid, 0, "cannot return to app without good build"};
    active_ = pty_open_ = false; trigger_ = Trigger::none; emit("RecoverToApp"); return {};
}

Status RescueSession::on_input(const nexus::core::interface::Input& input, const nexus::core::interface::RescueChord& chord,
                               std::uint8_t* pty_out, std::size_t pty_cap, InputResult& result, std::size_t text_offset) noexcept {
    result = InputResult{};
    if (nexus::core::interface::is_rescue_chord(input, chord)) {
        result.consumed = true;
        if (input.kind != nexus::core::interface::InputKind::key_down || input.repeated) return {};
        if (!active_) { activate_chord(); result.toggled = true; }
        else if (good_build_ready_) { active_ = pty_open_ = false; trigger_ = Trigger::none; result.toggled = true; emit("ToggleCloseByChord"); }
        return {};
    }
    if (!active_) return {};
    if (!pty_open_) return {Code::closed, 0, "rescue pty closed"};
    using K = nexus::core::interface::InputKind;
    switch (input.kind) {
    case K::key_down: {
        KeyCode kc = map_keysym(input.key_sym);
        if ((input.modifiers & nexus::core::interface::mod::shift) != 0 && (kc == KeyCode::page_up || kc == KeyCode::page_down)) {
            result.consumed = true;
            scroll_view(kc == KeyCode::page_up ? std::max<std::int32_t>(1, grid_.rows() / 2) : -std::max<std::int32_t>(1, grid_.rows() / 2));
            return {};
        }
        // A printable key reaches the shell as the text event the window sends with it: here only the keys with no
        // text of their own (Enter, the arrows, ...) and control chords are typed, so nothing is typed twice.
        // Nor is a key that is a name and no character, whatever is held: a modifier (X11's 0xFFxx, and Command on a Mac)
        // or one of AppKit's keys that the terminal has no sequence for (0xF7xx).
        const bool names_a_key = input.key_sym >= 0xF700u && input.key_sym <= 0xFFFFu;
        if (kc == KeyCode::unknown && (names_a_key || (input.modifiers & nexus::core::interface::mod::control) == 0)) {
            result.consumed = true;
            return {};
        }
        std::uint8_t kbuf[16]{};
        std::size_t kn = encode_key({kc, input.modifiers, kc != KeyCode::unknown ? 0u : input.key_sym, input.repeated}, kbuf, sizeof(kbuf));
        if (kn > 0) {
            if (!pty_out || kn > pty_cap) return {pty_out ? Code::too_long : Code::invalid, 0, "pty capacity insufficient"};
            std::memcpy(pty_out, kbuf, kn); result.bytes_written = kn; emit("RouteInput");
        }
        result.consumed = true; return {};
    }
    case K::text: {
        if (text_offset > input.text.size()) return {Code::invalid, 0, "text offset out of range"};
        if (text_offset == 0 && text_of_a_typed_key(input.text)) {
            result.consumed = true;
            return {};
        }
        std::size_t rem = input.text.size() - text_offset;
        if (rem == 0) { result.consumed = true; return {}; }
        if (!pty_out || pty_cap == 0) return {pty_out ? Code::too_long : Code::invalid, 0, "pty capacity insufficient"};
        std::size_t used = 0;
        result.bytes_written = sanitize_paste_slice(reinterpret_cast<const std::uint8_t*>(input.text.data() + text_offset), rem, pty_out, pty_cap, used);
        result.text_consumed = used; result.consumed = (used == rem);
        if (result.bytes_written > 0) emit("RouteInput");
        return {};
    }
    case K::scroll: result.consumed = true; if (std::int32_t d = static_cast<std::int32_t>(input.dy); d != 0) scroll_view(d); return {};
    case K::key_up: case K::pointer_down: case K::pointer_up: case K::pointer_move: case K::pointer_cancel: case K::resize: case K::focus:
    case K::pointer_leave: case K::paste: case K::drop:  // the rescue terminal takes no clipboard (Presenter::pop_input)
        result.consumed = true; return {};
    }
    return {};
}

void RescueSession::feed_pty(const std::uint8_t* data, std::size_t len) noexcept {
    if (!data || len == 0) return;
    bool wa = grid_.alt_active(), wov = parser_.osc_overflow();
    std::uint16_t osb = grid_.scrollback_len();
    VtState ost = parser_.state();
    parser_.feed(grid_, data, len);
    (void)wov;
    if (grid_.alt_active() != wa) emit(grid_.alt_active() ? "EnterAlt" : "LeaveAlt");
    else if ((ost == VtState::osc_string || ost == VtState::osc_escape) && parser_.state() == VtState::ground) emit("OscTerminate");
    else if (ost == VtState::osc_string || parser_.state() == VtState::osc_string || parser_.state() == VtState::osc_escape) emit("OscChunk");
    else if (grid_.scrollback_len() != osb || len > 0) emit("FeedPty");
}

Status RescueSession::resize(std::uint16_t c, std::uint16_t r) noexcept { Status s = grid_.resize(c, r); if (s.ok()) emit("Resize"); return s; }
void RescueSession::scroll_view(std::int32_t delta) noexcept { grid_.scroll_view(delta); emit(delta >= 0 ? "ScrollViewUp" : "ScrollViewDown"); }
Status RescueSession::render(const RenderTarget& target) const noexcept { return render_frame(grid_, banner_, target, active_); }

platform::Status DisplayRuntime::open(const window::WindowOptions& opts, std::uint32_t restart_budget, std::unique_ptr<window::BackendHost> host) {
    close();
    constexpr std::uint32_t kMaxRescueDimPx = 8192u;
    if (opts.rescue_width_px == 0 || opts.rescue_height_px == 0 || opts.rescue_width_px > kMaxRescueDimPx || opts.rescue_height_px > kMaxRescueDimPx)
        return {Code::invalid, 0, "rescue framebuffer dimensions out of bounds"};
    if (auto s = host ? presenter_.open_with_host(opts, std::move(host)) : presenter_.open(opts); !s.ok()) return s;
    rescue_w_ = opts.rescue_width_px; rescue_h_ = opts.rescue_height_px; restart_budget_ = restart_budget; chord_ = opts.interface_rescue;
    scale_ = static_cast<std::uint8_t>(std::max(1.0f, std::min(4.0f, opts.initial.scale)));
    FrameLayout ly = compute_layout(rescue_w_, rescue_h_, scale_);
    if (Status rs = session_.init(std::max<std::uint16_t>(1, ly.total_cols), std::max<std::uint16_t>(1, ly.pty_rows)); !rs.ok()) { presenter_.close(); return {rs.code, rs.os_error, rs.what}; }
    const std::uint64_t need = static_cast<std::uint64_t>(rescue_w_) * rescue_h_ * 4ull;
    try { rescue_rgba_.assign(static_cast<std::size_t>(need), 0); } catch (...) { presenter_.close(); return {Code::os, 0, "rescue framebuffer alloc failed"}; }
    return {};
}
void DisplayRuntime::close() noexcept { presenter_.close(); rescue_rgba_.clear(); }
platform::Status DisplayRuntime::step_frame(supervisor::Supervisor& sup, interface::FrameTick& out_tick) {
    // A refusal from the supervisor's step (a save it retries) is reported after the frame, never instead of it.
    const platform::Status stepped = sup.step();
    const bool persons = session_.active() && !notice_;  // opened by the person, or for a rescue
    sup.on_frame_tick(); const auto snap = sup.snapshot(); session_.sync_supervisor(snap, restart_budget_);
    using supervisor::Phase;
    // A store that opens for a second or more is shown as that, with no shell and no input; nothing else is there to show.
    const bool opening = snap.opening_ms >= 1000 && !session_.active();
    if (snap.phase == Phase::rescue) notice_ = false;
    else if (opening || (snap.phase == Phase::refused && !persons)) notice_ = true;
    if (session_.active() || opening) {
        if (Status rs = session_.render({rescue_rgba_.data(), rescue_w_, rescue_h_, rescue_w_ * 4u, scale_, RenderTarget::PixelFormat::rgba8}); !rs.ok()) return {rs.code, rs.os_error, rs.what};
        if (auto s = presenter_.submit_rescue_rgba(rescue_w_, rescue_h_, rescue_w_ * 4u, rescue_rgba_.data()); !s.ok()) return s;
    }
    if (auto s = presenter_.sync_supervisor(snap); !s.ok()) return s;
    if ((session_.active() || opening) && !presenter_.snapshot().rescue_active) { if (auto s = presenter_.enter_rescue(); !s.ok()) return s; }
    // The application is there: the view that stood for its start goes, without the person's chord.
    if (notice_ && snap.active_pair != 0 && (snap.phase == Phase::running || snap.phase == Phase::probation)) {
        const platform::Status left = !presenter_.snapshot().rescue_active ? platform::Status{}
                                      : session_.active()                  ? recover_to_app(snap.active_pair)
                                                                           : presenter_.exit_rescue(snap.active_pair);
        if (left.ok()) notice_ = false;     // else its first surface is not there yet: at a later frame
    }
    const platform::Status ticked = presenter_.tick_frame(out_tick);
    return stepped.ok() ? ticked : stepped;
}

platform::Status DisplayRuntime::route_next_input(bool& out_had_event, interface::Message& out_app_msg, window::OwnerId& out_target, std::vector<std::uint8_t>& out_pty_bytes) {
    out_had_event = false; out_pty_bytes.clear(); bool toggled = false;
    const auto chords = presenter_.snapshot().rescue_intercept_count;
    const bool popped = presenter_.pop_input(out_app_msg, out_target, toggled);
    if (!toggled && presenter_.snapshot().rescue_intercept_count != chords && presenter_.snapshot().rescue_active) {
        // The chord, with nothing to go back to: the view stays, and one that only told of a start gets its shell.
        session_.activate_chord();
        notice_ = false;
    }
    if (toggled) {
        out_had_event = true;
        if (presenter_.snapshot().rescue_active) {
            session_.activate_chord();
            notice_ = false;  // the person's now: it does not go by itself
        } else if (!session_.try_return_to_app().ok()) {
            // The chord asked to leave rescue with no good build to show: the window stays in rescue.
            return presenter_.enter_rescue();
        }
        return {};
    }
    if (!popped) return {};
    out_had_event = true;
    if (out_target == window::kRescueOwner && session_.active()) {
        std::uint8_t buf[64]{}; std::size_t off = 0;
        do {
            InputResult ir{};
            if (Status rs = session_.on_input(out_app_msg.input, chord_, buf, sizeof(buf), ir, off); !rs.ok()) return {rs.code, rs.os_error, rs.what};
            if (ir.bytes_written > 0) notice_ = false;  // they are at work in its shell: they leave it by the chord
            if (ir.bytes_written > 0) out_pty_bytes.insert(out_pty_bytes.end(), buf, buf + ir.bytes_written);
            off += ir.text_consumed;
            if (ir.consumed || ir.text_consumed == 0) break;
        } while (off < out_app_msg.input.text.size());
    }
    return {};
}

platform::Status DisplayRuntime::recover_to_app(window::OwnerId recovered_owner) {
    if (Status rs = session_.try_return_to_app(); !rs.ok()) return {rs.code, rs.os_error, rs.what};
    return presenter_.exit_rescue(recovered_owner);
}

} // namespace nexus::core::rescue
