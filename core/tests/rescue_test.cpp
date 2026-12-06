#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "rescue/rescue.h"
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

void* operator new(std::size_t sz) {
    if (g_track_allocs) ++g_alloc_count;
    void* p = std::malloc(sz == 0 ? 1 : sz);
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new[](std::size_t sz) { return ::operator new(sz); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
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
    InputResult ir{};

    g_alloc_count = 0;
    g_track_allocs = true;
    for (int i = 0; i < 64; ++i) sess.feed_pty(vt_stream, sizeof(vt_stream) - 1);
    sess.feed_pty(osc_chunk, sizeof(osc_chunk) - 1);
    for (int i = 0; i < 200; ++i) sess.feed_pty(reinterpret_cast<const std::uint8_t*>("AAAAAAAA"), 8);
    sess.feed_pty(reinterpret_cast<const std::uint8_t*>("\x07"), 1);
    (void)sess.on_input(arrow, chord, pty_out, sizeof(pty_out), ir);
    (void)encode_paste(reinterpret_cast<const std::uint8_t*>("logs"), 4, true, pty_out, sizeof(pty_out));
    sess.scroll_view(3);
    BannerInfo bi = banner_from_snapshot(snap, 3);
    CHECK(render_frame(sess.grid(), bi, rt, true).ok());
    g_track_allocs = false;
    CHECK(g_alloc_count == 0);
#endif
}

} // namespace

int main() {
    test_font_and_hidpi_pixels();
    test_sgr_utf8_and_alt_screen();
    test_osc_bomb_and_resize_torture();
    test_session_banner_and_chord_isolation();
    test_zero_steady_state_allocs();
    std::printf("core_rescue_test: %d failures\n", g_fails);
    return g_fails == 0 ? 0 : 1;
}
