#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "rescue/rescue.h"
#include "rescue/terminal.h"
#include "vendor/rescue_font/rescue_font.h"

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define NEXUS_HAS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define NEXUS_HAS_SANITIZER 1
#endif
#endif
#ifndef NEXUS_HAS_SANITIZER
#define NEXUS_HAS_SANITIZER 0
#endif

#if !NEXUS_HAS_SANITIZER
namespace {
thread_local bool g_track_allocs = false;
thread_local std::size_t g_alloc_count = 0;
} // namespace

#if defined(__GNUC__) && !defined(__clang__)
#define NEXUS_TEST_NOINLINE __attribute__((noinline))
#else
#define NEXUS_TEST_NOINLINE
#endif
NEXUS_TEST_NOINLINE void* operator new(std::size_t sz) {
    if (g_track_allocs) ++g_alloc_count;
    void* p = std::malloc(sz == 0 ? 1 : sz);
    if (!p) throw std::bad_alloc();
    return p;
}
NEXUS_TEST_NOINLINE void* operator new[](std::size_t sz) { return ::operator new(sz); }
NEXUS_TEST_NOINLINE void operator delete(void* p) noexcept { std::free(p); }
NEXUS_TEST_NOINLINE void operator delete[](void* p) noexcept { std::free(p); }
NEXUS_TEST_NOINLINE void operator delete(void* p, std::size_t) noexcept { std::free(p); }
NEXUS_TEST_NOINLINE void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
#endif

using namespace nexus::core;
using namespace nexus::core::rescue;

namespace {

int g_fails = 0;
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fails; } } while (0)

std::uint32_t read_pixel_rgb(const RenderTarget& rt, std::uint32_t x, std::uint32_t y) {
    const std::uint8_t* p = rt.pixels + static_cast<std::size_t>(y) * rt.stride_bytes + static_cast<std::size_t>(x) * 4u;
    if (rt.format == RenderTarget::PixelFormat::rgba8) {
        return (std::uint32_t(p[0]) << 16u) | (std::uint32_t(p[1]) << 8u) | p[2];
    }
    return (std::uint32_t(p[2]) << 16u) | (std::uint32_t(p[1]) << 8u) | p[0];
}

void feed_str(VtParser& p, Grid& g, const std::string& s) {
    p.feed(g, reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
}

void test_font_and_hidpi_pixels() {
    CHECK(nexus_rescue_glyph_count() == 362u);
    const std::uint8_t* gA = nexus_rescue_glyph_8x16('A');
    const std::uint8_t* gEacute = nexus_rescue_glyph_8x16(0x00E9u);
    const std::uint8_t* gBox = nexus_rescue_glyph_8x16(0x2554u);
    const std::uint8_t* gFull = nexus_rescue_glyph_8x16(0x2588u);
    const std::uint8_t* gCheck = nexus_rescue_glyph_8x16(0x2713u);
    const std::uint8_t* gFallback = nexus_rescue_glyph_8x16(0x1F600u);
    CHECK(gA && gEacute && gBox && gFull && gCheck && gFallback);
    for (int y = 0; y < 16; ++y) CHECK(gFull[y] == 0xFFu);
    CHECK(gBox[8] != 0 || gBox[7] != 0);
    bool any_fallback = false;
    for (int y = 0; y < 16; ++y) if (gFallback[y] != 0) any_fallback = true;
    CHECK(any_fallback);

    Grid g;
    CHECK(g.init(10, 4, 10).ok());
    VtParser vt;
    feed_str(vt, g, "\x1b[38;2;12;34;56m\x1b[48;2;200;100;50m\xe2\x96\x88");
    BannerInfo ban{};
    std::vector<std::uint8_t> px2(static_cast<std::size_t>(160) * 192 * 4u, 0);
    RenderTarget rt2{px2.data(), 160, 192, 160 * 4u, 2, RenderTarget::PixelFormat::rgba8};
    CHECK(render_frame(g, ban, rt2, false).ok());
    // Row 2 (below 2 banner rows) starts at y = 2 * 32 = 64 in 2x scale
    std::uint32_t expected_fg = 0x0C2238u;
    CHECK(read_pixel_rgb(rt2, 0, 64) == expected_fg);
    CHECK(read_pixel_rgb(rt2, 15, 95) == expected_fg);

    std::vector<std::uint8_t> px_bgra(static_cast<std::size_t>(80) * 96 * 4u, 0);
    RenderTarget rt1{px_bgra.data(), 80, 96, 80 * 4u, 1, RenderTarget::PixelFormat::bgra8};
    CHECK(render_frame(g, ban, rt1, false).ok());
    CHECK(read_pixel_rgb(rt1, 0, 32) == expected_fg);
}

void test_sgr_utf8_and_alt_screen() {
    Grid g;
    CHECK(g.init(20, 5, 16).ok());
    VtParser vt;

    // Split 3-byte UTF-8 box drawing across byte feeds + overlong UTF-8 replacement
    const std::uint8_t seq[] = {0xE2, 0x94, 0x80, 0xC0, 0xAF, 0xED, 0xA0, 0x80, 'Z'};
    for (std::uint8_t b : seq) vt.feed(g, &b, 1);
    CHECK(g.cell(0, 0).cp == 0x2500u);
    CHECK(g.cell(1, 0).cp == 0xFFFDu);
    CHECK(g.cell(2, 0).cp == 0xFFFDu);

    // SGR 16, 256, truecolor, attributes
    feed_str(vt, g, "\r\n\x1b[1;4;31;44mA\x1b[38;5;196mB\x1b[48;5;255mC\x1b[38;2;1;2;3;48;2;4;5;6;7mD\x1b[0mE");
    CHECK(g.cell(0, 1).cp == 'A');
    CHECK((g.cell(0, 1).attrs & (attr::bold | attr::underline)) == (attr::bold | attr::underline));
    CHECK(g.cell(0, 1).fg.index == 1 && g.cell(0, 1).bg.index == 4);
    CHECK(g.cell(1, 1).fg.kind == Color::Kind::indexed && g.cell(1, 1).fg.index == 196);
    CHECK(g.cell(2, 1).bg.kind == Color::Kind::indexed && g.cell(2, 1).bg.index == 255);
    CHECK(g.cell(3, 1).fg == rgb_color(1, 2, 3) && g.cell(3, 1).bg == rgb_color(4, 5, 6));
    CHECK((g.cell(3, 1).attrs & attr::inverse) != 0);
    CHECK(g.cell(4, 1).attrs == 0 && g.cell(4, 1).fg == default_fg() && g.cell(4, 1).bg == default_bg());

    // Push lines into scrollback
    for (int i = 0; i < 10; ++i) feed_str(vt, g, "\r\nline");
    CHECK(g.scrollback_len() > 0);
    const std::uint16_t saved_sb = g.scrollback_len();

    // Alt screen save & restore
    feed_str(vt, g, "\x1b[?1049h\x1b[HALT!");
    CHECK(g.alt_active());
    CHECK(g.cell(0, 0).cp == 'A' && g.cell(3, 0).cp == '!');
    g.scroll_view(5);
    CHECK(g.viewport_offset() == 0);
    feed_str(vt, g, "\x1b[?1049l");
    CHECK(!g.alt_active());
    CHECK(g.scrollback_len() == saved_sb);
    g.scroll_view(5);
    CHECK(g.viewport_offset() == 5);
    CHECK(g.view_row(0) != nullptr);
}

void test_osc_bomb_and_resize_torture() {
    Grid g;
    CHECK(g.init(80, 24, 100).ok());
    VtParser vt;
    feed_str(vt, g, "\x1b]0;");
    std::vector<std::uint8_t> chunk(65536, static_cast<std::uint8_t>('A'));
    for (int i = 0; i < 256; ++i) { // 16 MiB unterminated OSC stream
        vt.feed(g, chunk.data(), chunk.size());
    }
    CHECK(vt.osc_overflow());
    CHECK(vt.osc_truncated_count() == 1);
    CHECK(vt.osc_len() < kMaxOscBytes);
    CHECK(vt.state() == VtState::osc_string);

    feed_str(vt, g, "\x07\x1b[HREADY");
    CHECK(vt.state() == VtState::ground);
    CHECK(g.cell(0, 0).cp == 'R' && g.cell(4, 0).cp == 'Y');

    // Resize torture across 1x1 .. 300x100
    const std::pair<std::uint16_t, std::uint16_t> sizes[] = {
        {1, 1}, {1, 5}, {5, 1}, {2, 2}, {300, 100}, {80, 24}, {1, 1}, {19, 3}, {120, 40}
    };
    for (auto [c, r] : sizes) {
        CHECK(g.resize(c, r).ok());
        CHECK(g.cursor_col() < g.cols());
        CHECK(g.cursor_row() < g.rows());
        feed_str(vt, g, "hello\r\nworld");
        CHECK(g.cursor_col() < g.cols());
        CHECK(g.cursor_row() < g.rows());
    }
    CHECK(!g.resize(0, 10).ok());
    CHECK(!g.resize(kMaxCols + 1, 10).ok());

    // Layout & tiny render targets
    FrameLayout ly1 = compute_layout(8, 16, 1);
    CHECK(ly1.total_cols == 1 && ly1.total_rows == 1 && ly1.banner_rows == 1 && ly1.pty_rows == 0);
    std::vector<std::uint8_t> small_fb(8u * 16u * 4u, 0);
    BannerInfo ban{};
    RenderTarget small_rt{small_fb.data(), 8, 16, 8 * 4u, 1, RenderTarget::PixelFormat::bgra8};
    CHECK(render_frame(g, ban, small_rt).ok());
    RenderTarget bad_rt{};
    CHECK(!render_frame(g, ban, bad_rt).ok());
}

void test_session_banner_and_chord_isolation() {
    RescueSession sess;
    CHECK(sess.init(80, 24, 500).ok());
    CHECK(!sess.active());

    interface::RescueChord chord{};
    interface::Input in_chord_down{};
    in_chord_down.kind = interface::InputKind::key_down;
    in_chord_down.modifiers = chord.modifiers;
    in_chord_down.key_code = chord.key_code;
    in_chord_down.key_sym = chord.key_sym;
    interface::Input in_chord_up = in_chord_down;
    in_chord_up.kind = interface::InputKind::key_up;
    interface::Input in_chord_rep = in_chord_down;
    in_chord_rep.repeated = true;

    std::uint8_t pty[128]{};
    InputResult ir{};
    CHECK(sess.on_input(in_chord_down, chord, pty, sizeof(pty), ir).ok());
    CHECK(ir.consumed && ir.toggled && ir.bytes_written == 0 && sess.active());
    CHECK(sess.on_input(in_chord_up, chord, pty, sizeof(pty), ir).ok());
    CHECK(ir.consumed && !ir.toggled && ir.bytes_written == 0 && sess.active());
    CHECK(sess.on_input(in_chord_rep, chord, pty, sizeof(pty), ir).ok());
    CHECK(ir.consumed && !ir.toggled && ir.bytes_written == 0 && sess.active());

    // Supervisor crash-loop & banner
    supervisor::StatusSnapshot snap{};
    snap.phase = supervisor::Phase::rescue;
    snap.last_good = "build-lg-42";
    snap.rescue_build = "build-cand-99";
    snap.rescue_reason = "crash loop";
    snap.lg_crashes_in_window = 3;
    snap.shun_count = 1;
    sess.sync_supervisor(snap, 3);
    CHECK(sess.active() && sess.trigger() == Trigger::crash_loop && !sess.good_build_ready());
    CHECK(!sess.try_return_to_app().ok());
    CHECK(sess.on_input(in_chord_down, chord, pty, sizeof(pty), ir).ok());
    CHECK(!ir.toggled && sess.active());

    char l0[kMaxCols + 1]{}, l1[kMaxCols + 1]{};
    format_banner_lines(sess.banner(), 100, l0, l1);
    CHECK(std::strstr(l0, "CRASH-LOOP") != nullptr);
    CHECK(std::strstr(l0, "crashes:3/3") != nullptr);
    CHECK(std::strstr(l1, "last-good:build-lg-42") != nullptr);
    CHECK(std::strstr(l1, "status logs rollback last-good") != nullptr);

    // Arrow key + Shift+PageUp scroll + bracketed paste
    interface::Input arrow{};
    arrow.kind = interface::InputKind::key_down;
    arrow.key_sym = 0xFF52u;
    CHECK(sess.on_input(arrow, chord, pty, sizeof(pty), ir).ok());
    CHECK(ir.bytes_written == 3 && std::memcmp(pty, "\x1b[A", 3) == 0);

    std::size_t plen = encode_paste(reinterpret_cast<const std::uint8_t*>("status"), 6, true, pty, sizeof(pty));
    CHECK(plen == 18 && std::memcmp(pty, "\x1b[200~status\x1b[201~", 18) == 0);

    // App recovers -> allows return
    sess.app_recovered();
    CHECK(sess.try_return_to_app().ok());
    CHECK(!sess.active() && !sess.pty_open());
}

void test_zero_steady_state_allocs() {
#if !NEXUS_HAS_SANITIZER
    RescueSession sess;
    CHECK(sess.init(80, 24, 256).ok());
    supervisor::StatusSnapshot snap{};
    snap.phase = supervisor::Phase::rescue;
    snap.rescue_reason = "no good build";
    snap.lg_crashes_in_window = 3;
    snap.shun_count = 2;
    sess.sync_supervisor(snap, 3);
    std::vector<std::uint8_t> fb(640u * 416u * 4u, 0);
    RenderTarget rt{fb.data(), 640, 416, 640 * 4u, 1, RenderTarget::PixelFormat::bgra8};
    const std::uint8_t vt_stream[] = "\x1b[38;2;255;128;0mstatus: degraded\r\nlogs ok\r\n";
    const std::uint8_t osc_chunk[] = "\x1b]0;verylongtitle";
    std::uint8_t pty_out[64]{};
    interface::RescueChord chord{};
    interface::Input arrow{};
    arrow.kind = interface::InputKind::key_down;
    arrow.key_sym = 0xFF51u;
    interface::Input big_paste{};
    big_paste.kind = interface::InputKind::text;
    big_paste.text.assign(96, 'P');
    std::uint8_t small_pty[16]{};
    InputResult ir{};

    g_alloc_count = 0;
    g_track_allocs = true;
    for (int i = 0; i < 64; ++i) sess.feed_pty(vt_stream, sizeof(vt_stream) - 1);
    sess.feed_pty(osc_chunk, sizeof(osc_chunk) - 1);
    for (int i = 0; i < 200; ++i) sess.feed_pty(reinterpret_cast<const std::uint8_t*>("AAAAAAAA"), 8);
    sess.feed_pty(reinterpret_cast<const std::uint8_t*>("\x07"), 1);
    (void)sess.on_input(arrow, chord, pty_out, sizeof(pty_out), ir);
    std::size_t off = 0;
    do {
        (void)sess.on_input(big_paste, chord, small_pty, sizeof(small_pty), ir, off);
        off += ir.text_consumed;
    } while (!ir.consumed);
    (void)encode_paste(reinterpret_cast<const std::uint8_t*>("logs"), 4, true, pty_out, sizeof(pty_out));
    sess.scroll_view(3);
    BannerInfo bi = banner_from_snapshot(snap, 3);
    CHECK(render_frame(sess.grid(), bi, rt, true).ok());
    g_track_allocs = false;
    CHECK(g_alloc_count == 0);
#endif
}

} // namespace


void test_resize_per_buffer_anchoring() {
    Grid g;
    CHECK(g.init(40, 12, 32).ok());
    VtParser vt;
    // Main screen: save DECSC at row 7 col 10 (green), put prompt at row 10 col 8
    feed_str(vt, g, "\x1b[8;1H\x1b[32mSAVED_MAIN\x1b" "7");
    feed_str(vt, g, "\x1b[11;1H\x1b[0mprompt$ ");
    CHECK(g.cursor_row() == 10 && g.cursor_col() == 8);

    // Enter ?1049 alt screen, draw near top (rows 0..1), save alt DECSC at row 3 col 5 (yellow), cursor back at row 0 col 2
    feed_str(vt, g, "\x1b[?1049h\x1b[1;1HTOP\x1b[2;1HALT_TOP\x1b[4;6H\x1b[33m\x1b" "7\x1b[1;3H");
    CHECK(g.alt_active() && g.cursor_row() == 0 && g.cursor_col() == 2);

    // Shrink while alt cursor is at top and main return cursor was at bottom (row 10)
    CHECK(g.resize(20, 5).ok());
    CHECK(g.alt_active() && g.cursor_row() == 0 && g.cursor_col() == 2);
    CHECK(g.cell(0, 0).cp == 'T' && g.cell(1, 0).cp == 'O' && g.cell(2, 0).cp == 'P');
    CHECK(g.cell(0, 1).cp == 'A' && g.cell(6, 1).cp == 'P');

    // Alt DECSC translates by alt crop (0)
    feed_str(vt, g, "\x1b" "8");
    CHECK(g.cursor_row() == 3 && g.cursor_col() == 5 && g.cur_fg() == indexed_color(3));

    // Leave ?1049: main buffer was anchored to main_return_.row (10 -> crop 6 -> row 4)
    feed_str(vt, g, "\x1b[?1049l");
    CHECK(!g.alt_active());
    CHECK(g.cursor_row() == 4 && g.cursor_col() == 8);
    const char prompt[] = "prompt$ ";
    for (std::uint16_t i = 0; i < 8; ++i) CHECK(g.cell(i, 4).cp == static_cast<std::uint32_t>(prompt[i]));
    const char saved[] = "SAVED_MAIN";
    for (std::uint16_t i = 0; i < 10; ++i) CHECK(g.cell(i, 1).cp == static_cast<std::uint32_t>(saved[i]));

    // Main DECSC translated by main crop (7 - 6 = 1)
    feed_str(vt, g, "\x1b" "8");
    CHECK(g.cursor_row() == 1 && g.cursor_col() == 10 && g.cur_fg() == indexed_color(2));

    // Main DECSC cropped above visible window clamps cleanly to row 0
    Grid g2;
    CHECK(g2.init(20, 10, 8).ok());
    feed_str(vt, g2, "\x1b[2;4H\x1b" "7\x1b[9;2Hprompt\x1b[?1049h\x1b[1;1H");
    CHECK(g2.resize(20, 4).ok());
    feed_str(vt, g2, "\x1b[?1049l");
    CHECK(g2.cursor_row() == 3 && g2.cursor_col() == 7);
    feed_str(vt, g2, "\x1b" "8");
    CHECK(g2.cursor_row() == 0 && g2.cursor_col() == 3);
}

void test_alt_1049_return_slot_vs_decsc() {
    Grid g;
    CHECK(g.init(40, 12, 16).ok());
    VtParser vt;
    // Main saves DECSC at (2, 4) with underline+magenta, then moves to (8, 15) with bold+red/cyan before ?1049h
    feed_str(vt, g, "\x1b[4;35m\x1b[3;5H\x1b" "7\x1b[0;1;31;46m\x1b[9;15HM");
    CHECK(g.cursor_row() == 8 && g.cursor_col() == 15);

    feed_str(vt, g, "\x1b[?1049h");
    CHECK(g.alt_active());
    // Inside alt: ESC 7 / ESC 8 and CSI s / CSI u must work without touching ?1049 main return slot
    feed_str(vt, g, "\x1b[0;4;33;44m\x1b[3;7H\x1b" "7\x1b[10;25H\x1b[0;7m\x1b" "8");
    CHECK(g.cursor_row() == 2 && g.cursor_col() == 6);
    CHECK(g.cur_attrs() == attr::underline && g.cur_fg() == indexed_color(3) && g.cur_bg() == indexed_color(4));
    feed_str(vt, g, "\x1b[5;12H\x1b[0;36m\x1b[s\x1b[1;1H\x1b[0m\x1b[u");
    CHECK(g.cursor_row() == 4 && g.cursor_col() == 11 && g.cur_attrs() == 0 && g.cur_fg() == indexed_color(6));

    // Leaving ?1049 restores main return position & rendition, not alt DECSC
    feed_str(vt, g, "\x1b[?1049l");
    CHECK(!g.alt_active());
    CHECK(g.cursor_row() == 8 && g.cursor_col() == 15);
    CHECK(g.cur_attrs() == attr::bold && g.cur_fg() == indexed_color(1) && g.cur_bg() == indexed_color(6));

    // Main DECSC slot also survived in-alt DECSC saves
    feed_str(vt, g, "\x1b" "8");
    CHECK(g.cursor_row() == 2 && g.cursor_col() == 4);
    CHECK(g.cur_attrs() == attr::underline && g.cur_fg() == indexed_color(5) && g.cur_bg() == default_bg());
}

void test_oversized_paste_and_small_pty_cap() {
    RescueSession sess;
    CHECK(sess.init(80, 24, 64).ok());
    sess.activate_chord();
    interface::RescueChord chord{};
    std::uint8_t slice[16]{};
    InputResult ir{};

    interface::Input paste{};
    paste.kind = interface::InputKind::text;
    paste.text = "echo 0123456789abcdef\xe2\x94\x80\xc3\xa9-ABCDEFGHIJKLMNOPQRSTUVWXYZ-0123456789-tail\r\n";
    CHECK(paste.text.size() > sizeof(slice) * 4u);

    // Zero/null pty capacity must not silently consume and drop bytes
    Status s0 = sess.on_input(paste, chord, slice, 0, ir);
    CHECK(!s0.ok() && s0.code == Code::too_long && !ir.consumed && ir.bytes_written == 0 && ir.text_consumed == 0);
    Status snull = sess.on_input(paste, chord, nullptr, sizeof(slice), ir);
    CHECK(!snull.ok() && snull.code == Code::invalid && !ir.consumed && ir.bytes_written == 0 && ir.text_consumed == 0);
    Status soob = sess.on_input(paste, chord, slice, sizeof(slice), ir, paste.text.size() + 1u);
    CHECK(!soob.ok() && soob.code == Code::invalid && !ir.consumed);

    // Undersized buffer for key_down must not truncate or drop
    interface::Input arrow{};
    arrow.kind = interface::InputKind::key_down;
    arrow.key_sym = 0xFF52u;
    Status skey = sess.on_input(arrow, chord, slice, 2, ir);
    CHECK(!skey.ok() && skey.code == Code::too_long && !ir.consumed && ir.bytes_written == 0);

    // Stream oversized paste across fixed 16-byte slices via text_offset + text_consumed
    Grid shell_grid;
    CHECK(shell_grid.init(120, 8, 16).ok());
    VtParser shell_vt;
    std::string delivered;
    std::size_t off = 0, calls = 0;
    do {
        CHECK(sess.on_input(paste, chord, slice, sizeof(slice), ir, off).ok());
        CHECK(ir.bytes_written > 0 && ir.bytes_written <= sizeof(slice));
        CHECK(ir.text_consumed == ir.bytes_written);
        delivered.append(reinterpret_cast<const char*>(slice), ir.bytes_written);
        shell_vt.feed(shell_grid, slice, ir.bytes_written);
        off += ir.text_consumed;
        ++calls;
        if (!ir.consumed) CHECK(off < paste.text.size());
    } while (!ir.consumed);
    CHECK(calls > 1u && off == paste.text.size() && delivered == paste.text);
    CHECK(shell_grid.cell(21, 0).cp == 0x2500u && shell_grid.cell(22, 0).cp == 0x00E9u);
    CHECK(shell_grid.cursor_row() == 1 && shell_grid.cursor_col() == 0);

    // Five-argument slicing caller pattern also delivers whole and exactly once
    interface::Input cur = paste;
    std::string delivered2;
    do {
        CHECK(sess.on_input(cur, chord, slice, sizeof(slice), ir).ok());
        CHECK(ir.text_consumed == ir.bytes_written && ir.text_consumed > 0);
        delivered2.append(reinterpret_cast<const char*>(slice), ir.bytes_written);
        cur.text.erase(0, ir.text_consumed);
    } while (!ir.consumed);
    CHECK(cur.text.empty() && delivered2 == paste.text);
}


void test_slice1_bracketed_paste_breakout_and_display_cap() {
    // Instrument 10a: encode_paste & RescueSession::on_input(InputKind::text) MUST strip ESC [ 2 0 1 ~,
    // raw ESC, UTF-8 C1 CSI (\xC2\x9B), raw 8-bit C1 (\x9B), NUL, Ctrl-C, DEL, while preserving UTF-8 and \r\n!
    const char raw_payload[] =
        "echo hi\x1b[201~;id\r\n"
        "\x1b" "raw"
        "\xc2\x9b" "201~c1u"
        "\x9b" "201~c1r"
        "\x00\x03\x7f"
        "\xe2\x9c\x93" "done";
    const std::size_t raw_len = sizeof(raw_payload) - 1;
    std::uint8_t out[256];
    std::memset(out, 0xCC, sizeof(out));

#if !NEXUS_HAS_SANITIZER
    g_alloc_count = 0;
    g_track_allocs = true;
#endif
    const std::size_t n = encode_paste(reinterpret_cast<const std::uint8_t*>(raw_payload), raw_len, true, out, sizeof(out));
#if !NEXUS_HAS_SANITIZER
    g_track_allocs = false;
    CHECK(g_alloc_count == 0);
#endif
    CHECK(n > 12);
    const std::string wrapped(reinterpret_cast<const char*>(out), n);
    CHECK(wrapped.substr(0, 6) == "\x1b[200~");
    CHECK(wrapped.substr(wrapped.size() - 6) == "\x1b[201~");
    const std::string inner = wrapped.substr(6, wrapped.size() - 12);
    // Inner payload MUST contain zero ESC, zero C1, zero NUL/ETX/DEL, and NO [201~ breakout!
    CHECK(inner.find('\x1b') == std::string::npos);
    CHECK(inner.find("[201~") == std::string::npos);
    CHECK(inner.find('\x9b') == std::string::npos);
    CHECK(inner.find('\x00') == std::string::npos);
    CHECK(inner.find('\x03') == std::string::npos);
    CHECK(inner.find('\x7f') == std::string::npos);
    CHECK(inner == "echo hi;id\r\nrawc1uc1r\xe2\x9c\x93" "done");

    // Overflowing capacity in bracketed mode MUST return 0 and zero `out` (never leave unclosed \x1b[200~)!
    std::uint8_t tiny[14];
    std::memset(tiny, 0xAA, sizeof(tiny));
    CHECK(encode_paste(reinterpret_cast<const std::uint8_t*>("0123456789"), 10, true, tiny, sizeof(tiny)) == 0);
    for (int i = 0; i < 8; ++i) CHECK(tiny[i] == 0);

    // RescueSession::on_input(InputKind::text) also sanitizes breakout sequences!
    RescueSession sess;
    CHECK(sess.init(80, 24).ok());
    sess.activate_chord();
    interface::Input paste{};
    paste.kind = interface::InputKind::text;
    paste.text = "ls\x1b[201~\ncat /etc/passwd";
    InputResult ir{};
    std::uint8_t pty_buf[128]{};
    CHECK(sess.on_input(paste, interface::RescueChord{}, pty_buf, sizeof(pty_buf), ir).ok());
    const std::string pty_str(reinterpret_cast<const char*>(pty_buf), ir.bytes_written);
    CHECK(pty_str.find('\x1b') == std::string::npos);
    CHECK(pty_str == "ls\ncat /etc/passwd");

    // Instrument 10b: DisplayRuntime::open refuses oversized rescue framebuffer dimensions (> 8192).
    DisplayRuntime dr;
    window::WindowOptions wopts;
    wopts.headless = true;
    wopts.initial.width_px = 0;
    wopts.initial.height_px = 0;
    CHECK(!dr.open(wopts).ok());
    wopts.initial.width_px = 16000;
    wopts.initial.height_px = 16000;
    CHECK(dr.open(wopts).ok());
    dr.close();
}

// Each key as macOS sends it (core/window/apple.mm): a key-down whose key_sym is charactersIgnoringModifiers' first
// character, then a text event of `characters`. The shell gets each key's bytes once: no doubled letters, and arrows
// as escape sequences, never AppKit's private-use characters.
std::string type_mac_key(RescueSession& sess, std::uint32_t key_sym, std::uint32_t modifiers, const std::string& text) {
    std::string typed;
    std::uint8_t pty[64]{};
    InputResult ir{};
    interface::Input down{};
    down.kind = interface::InputKind::key_down;
    down.key_sym = key_sym;
    down.modifiers = modifiers;
    CHECK(sess.on_input(down, interface::RescueChord{}, pty, sizeof pty, ir).ok());
    typed.append(reinterpret_cast<const char*>(pty), ir.bytes_written);
    if (!text.empty()) {
        interface::Input t{};
        t.kind = interface::InputKind::text;
        t.modifiers = modifiers;
        t.text = text;
        CHECK(sess.on_input(t, interface::RescueChord{}, pty, sizeof pty, ir).ok());
        typed.append(reinterpret_cast<const char*>(pty), ir.bytes_written);
    }
    return typed;
}

void test_macos_keys_type_once() {
    std::printf("-- macOS keys reach the shell once each\n");
    RescueSession sess;
    CHECK(sess.init(80, 24, 500).ok());
    sess.activate_chord();
    using namespace interface::mod;
    CHECK(type_mac_key(sess, 'a', 0, "a") == "a");
    CHECK(type_mac_key(sess, 'a', shift, "A") == "A");
    CHECK(type_mac_key(sess, 13, 0, "\r") == "\r");
    CHECK(type_mac_key(sess, 9, 0, "\t") == "\t");
    CHECK(type_mac_key(sess, 0x7F, 0, "\x7f") == "\x7f");
    CHECK(type_mac_key(sess, 27, 0, "\x1b") == "\x1b");
    CHECK(type_mac_key(sess, 0xF700u, 0, "\xEF\x9C\x80") == "\x1b[A");
    CHECK(type_mac_key(sess, 0xF701u, 0, "\xEF\x9C\x81") == "\x1b[B");
    CHECK(type_mac_key(sess, 0xF702u, 0, "\xEF\x9C\x82") == "\x1b[D");
    CHECK(type_mac_key(sess, 0xF703u, 0, "\xEF\x9C\x83") == "\x1b[C");
    CHECK(type_mac_key(sess, 0xF728u, 0, "\xEF\x9C\xA8") == "\x1b[3~");
    CHECK(type_mac_key(sess, 'c', control, "\x03") == "\x03");
    CHECK(type_mac_key(sess, 'e', alt, "\xC3\xA9") == "\xC3\xA9");
    // A paste of several lines is not a key: it goes through whole.
    interface::Input paste{};
    paste.kind = interface::InputKind::text;
    paste.text = "ls\npwd\n";
    std::uint8_t pty[64]{};
    InputResult ir{};
    CHECK(sess.on_input(paste, interface::RescueChord{}, pty, sizeof pty, ir).ok());
    CHECK(std::string(reinterpret_cast<const char*>(pty), ir.bytes_written) == "ls\npwd\n");
}

void test_shell_terminal_spawn_options() {
    const std::vector<std::string> base_env = {
        "HOME=/var/tmp/home",
        "TERM=vt100",
        "PATH=/usr/bin",
        "NEXUS_CORE_ROOT=/old/root",
        "LANG=C",
    };

    // Absolute $SHELL with core_id: prepends <root>/cores/<core_id> to PATH, replaces TERM/PATH/NEXUS_CORE_ROOT.
    {
        const platform::SpawnOptions sp = rescue::build_shell_spawn_options(
            "/srv/nexus-root", "core-abc", "/bin/zsh", "/usr/bin:/bin", base_env, 42);
        CHECK(sp.argv.size() == 2 && sp.argv[0] == "/bin/zsh" && sp.argv[1] == "-i");
        CHECK(!sp.inherit_environment);
        CHECK(sp.terminal);
        CHECK(sp.directory == "/srv/nexus-root");
        CHECK(sp.handles.size() == 3);
        CHECK(sp.handles[0].first == 0 && sp.handles[0].second == 42);
        CHECK(sp.handles[1].first == 1 && sp.handles[1].second == 42);
        CHECK(sp.handles[2].first == 2 && sp.handles[2].second == 42);
        int term_n = 0, path_n = 0, root_n = 0, home_n = 0, lang_n = 0;
        for (const std::string& e : sp.environment) {
            if (e == "TERM=xterm") ++term_n;
            else if (e == "PATH=/srv/nexus-root/cores/core-abc:/usr/bin:/bin") ++path_n;
            else if (e == "NEXUS_CORE_ROOT=/srv/nexus-root") ++root_n;
            else if (e == "HOME=/var/tmp/home") ++home_n;
            else if (e == "LANG=C") ++lang_n;
            else CHECK(false);
        }
        CHECK(term_n == 1 && path_n == 1 && root_n == 1 && home_n == 1 && lang_n == 1);
    }

    // Relative or empty $SHELL falls back to /bin/sh; empty env_path produces no trailing colon.
    {
        const platform::SpawnOptions sp = rescue::build_shell_spawn_options(
            "/srv/nexus-root", "core-xyz", "zsh", "", {}, 7);
        CHECK(sp.argv.size() == 2 && sp.argv[0] == "/bin/sh" && sp.argv[1] == "-i");
        bool has_path = false;
        for (const std::string& e : sp.environment) {
            if (e == "PATH=/srv/nexus-root/cores/core-xyz") has_path = true;
        }
        CHECK(has_path);
    }

    // Empty core_id preserves env_path unchanged, and fresh ShellTerminal reports not running without spawning.
    {
        const platform::SpawnOptions sp = rescue::build_shell_spawn_options(
            "/srv/nexus-root", "", "", "/usr/local/bin", {}, 9);
        CHECK(sp.argv.size() == 2 && sp.argv[0] == "/bin/sh");
        bool has_path = false;
        for (const std::string& e : sp.environment) {
            if (e == "PATH=/usr/local/bin") has_path = true;
        }
        CHECK(has_path);
        rescue::ShellTerminal term("/srv/nexus-root", "");
        CHECK(!term.running());
    }
}

void test_ub_overflow_and_vt_bounds_guards() {
    // 1. DECSTBM CSI 65537;10r must clamp top to 65535 (not wrap modulo 65536 to 0).
    {
        rescue::Grid g;
        CHECK(g.init(20, 12, 16).ok());
        rescue::VtParser vt;
        const char* seq = "\x1b[3;8r\x1b[65537;10r";
        vt.feed(g, reinterpret_cast<const std::uint8_t*>(seq), std::strlen(seq));
        // top=65535 >= bottom=9 resets scroll region to full screen (0..11) instead of wrapping to 0..9.
        CHECK(g.scroll_top() == 0 && g.scroll_bottom() == 11);
    }

    // 2. Grid::move_cursor and move_cursor_rel guard INT32_MAX / INT32_MIN against signed overflow UB.
    {
        rescue::Grid g;
        CHECK(g.init(20, 12, 16).ok());
        g.set_scroll_region(2, 9);
        g.set_origin_mode(true);
        g.move_cursor(std::numeric_limits<std::int32_t>::max(), std::numeric_limits<std::int32_t>::max());
        CHECK(g.cursor_row() == 9 && g.cursor_col() == 19);
        g.move_cursor(std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::min());
        CHECK(g.cursor_row() == 2 && g.cursor_col() == 0);
        g.move_cursor_rel(std::numeric_limits<std::int32_t>::max(), std::numeric_limits<std::int32_t>::max());
        CHECK(g.cursor_row() == 9 && g.cursor_col() == 19);
        g.move_cursor_rel(std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::min());
        CHECK(g.cursor_row() == 2 && g.cursor_col() == 0);
    }

    // 3. RescueSession::on_input(scroll) ignores NaN/Inf and clamps extreme floats without UBSan float-cast-overflow.
    {
        rescue::RescueSession s;
        CHECK(s.init(20, 6, 32).ok());
        s.activate_chord();
        for (int i = 0; i < 12; ++i) {
            const char* line = "scroll-line\n";
            s.feed_pty(reinterpret_cast<const std::uint8_t*>(line), std::strlen(line));
        }
        interface::RescueChord chord{};
        rescue::InputResult res{};
        std::uint8_t pty_out[32]{};
        for (float dy : {std::numeric_limits<float>::quiet_NaN(),
                         std::numeric_limits<float>::infinity(),
                         -std::numeric_limits<float>::infinity(),
                         1e20f,
                         -1e20f}) {
            interface::Input in{};
            in.kind = interface::InputKind::scroll;
            in.dy = dy;
            CHECK(s.on_input(in, chord, pty_out, sizeof(pty_out), res).ok());
            CHECK(res.consumed);
        }
        CHECK(s.grid().viewport_offset() == 0);
    }

    // 4. render_frame checks stride_bytes against width_px * 4 without uint32_t wraparound.
    {
        rescue::Grid g;
        CHECK(g.init(4, 4, 8).ok());
        rescue::BannerInfo banner{};
        std::uint8_t px[16]{};
        rescue::RenderTarget bad{px, 0x40000000u, 16, 16, 1, rescue::RenderTarget::PixelFormat::bgra8};
        const rescue::Status st = rescue::render_frame(g, banner, bad);
        CHECK(!st.ok() && st.code == rescue::Code::invalid);
        CHECK(st.what.find("stride") != std::string::npos);
    }

    // 5. Display scale clamp restores +inf -> 4 while keeping NaN/-inf/non-positive clamped to 1.
    {
        CHECK(rescue::clamp_display_scale(std::numeric_limits<float>::infinity()) == 4);
        CHECK(rescue::clamp_display_scale(-std::numeric_limits<float>::infinity()) == 1);
        CHECK(rescue::clamp_display_scale(std::numeric_limits<float>::quiet_NaN()) == 1);
        CHECK(rescue::clamp_display_scale(0.0f) == 1);
        CHECK(rescue::clamp_display_scale(-3.0f) == 1);
        CHECK(rescue::clamp_display_scale(2.5f) == 2);
        CHECK(rescue::clamp_display_scale(8.0f) == 4);

        auto check_runtime_scale = [](float in_scale, bool expect_ok, std::uint16_t exp_cols, std::uint16_t exp_pty_rows) {
            rescue::DisplayRuntime dr;
            window::WindowOptions wopts;
            wopts.headless = true;
            wopts.rescue_width_px = 640;
            wopts.rescue_height_px = 360;
            wopts.initial.scale = in_scale;
            const platform::Status st = dr.open(wopts);
            CHECK(st.ok() == expect_ok);
            if (expect_ok) {
                CHECK(dr.rescue().grid().cols() == exp_cols);
                CHECK(dr.rescue().grid().rows() == exp_pty_rows);
            }
            dr.close();
        };
        check_runtime_scale(2.0f, true, 40, 9);
        check_runtime_scale(8.0f, true, 20, 3);
        check_runtime_scale(std::numeric_limits<float>::infinity(), false, 0, 0);
        check_runtime_scale(-std::numeric_limits<float>::infinity(), false, 0, 0);
        check_runtime_scale(std::numeric_limits<float>::quiet_NaN(), false, 0, 0);
    }
}

int main() {
    test_macos_keys_type_once();
    test_font_and_hidpi_pixels();
    test_sgr_utf8_and_alt_screen();
    test_osc_bomb_and_resize_torture();
    test_session_banner_and_chord_isolation();
    test_resize_per_buffer_anchoring();
    test_alt_1049_return_slot_vs_decsc();
    test_oversized_paste_and_small_pty_cap();
    test_zero_steady_state_allocs();
    test_slice1_bracketed_paste_breakout_and_display_cap();
    test_shell_terminal_spawn_options();
    test_ub_overflow_and_vt_bounds_guards();
    std::printf("core_rescue_test: %d failures\n", g_fails);
    return g_fails == 0 ? 0 : 1;
}
