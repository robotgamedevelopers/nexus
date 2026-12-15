// Standalone adversarial & ASan/UBSan tests for untouched app/window modules:
//   - client_lock.{h,cpp}: NaN/Inf idle_seconds & timestamps, stale/zero attempt, game override refusal
//   - terminal_audio.{h,cpp}: ScrollPhysics NaN/Inf, TerminalTabView CSI overflow/OOB line_text/huge OSC/
//     UTF-8 & control chars/handover bounds, UiAudioEngine NaN/Inf/huge pack_cue & OOB CueSlot.
#include "client_lock.h"
#include "terminal_audio.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>

namespace {

namespace win_ns = nexus::app::window;

int g_checks = 0;

void fail_check(const char* expr, int line) {
    std::fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, line, expr);
    std::exit(1);
}

#define CHECK(expr)                      \
    do {                                 \
        ++g_checks;                      \
        if (!(expr)) {                   \
            fail_check(#expr, __LINE__); \
        }                                \
    } while (0)

void test_client_lock_adversarial() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    // Constructor with NaN / +Inf / -Inf / 0 must clamp safely into [1, 86400] and never disable idle relock.
    {
        win_ns::ClientLock lk_nan(nan, true);
        CHECK(std::isfinite(lk_nan.idle_seconds()) && lk_nan.idle_seconds() == 1.0);
        win_ns::ClientLock lk_inf(inf, true);
        CHECK(std::isfinite(lk_inf.idle_seconds()) && lk_inf.idle_seconds() == 1.0);
        win_ns::ClientLock lk_neg(-inf, true);
        CHECK(std::isfinite(lk_neg.idle_seconds()) && lk_neg.idle_seconds() == 1.0);
    }

    win_ns::ClientLock lock(10.0, true);
    CHECK(lock.state() == win_ns::LockState::Locked);
    CHECK(!lock.draws_content());

    // set_idle_seconds_from_engine must refuse NaN, +Inf, -Inf, < 1.0, > 86400.0.
    CHECK(!lock.set_idle_seconds_from_engine(nan).is_ok());
    CHECK(!lock.set_idle_seconds_from_engine(inf).is_ok());
    CHECK(!lock.set_idle_seconds_from_engine(-inf).is_ok());
    CHECK(!lock.set_idle_seconds_from_engine(0.99).is_ok());
    CHECK(!lock.set_idle_seconds_from_engine(86400.1).is_ok());
    CHECK(lock.idle_seconds() == 10.0);
    CHECK(lock.set_idle_seconds_from_engine(15.0).is_ok());
    CHECK(lock.idle_seconds() == 15.0);

    // Game/Starlark override refusal invariant.
    CHECK(!lock.reject_game_lock_action("starlark", "unlock").is_ok());
    CHECK(lock.state() == win_ns::LockState::Locked);

    // Stale / zero attempt answers ignored.
    CHECK(!lock.answer(0u, win_ns::LockAnswer::Granted, 100.0));
    const std::uint64_t a1 = lock.prompt();
    CHECK(a1 == 1u && lock.state() == win_ns::LockState::Prompting);
    CHECK(!lock.answer(a1 + 1u, win_ns::LockAnswer::Granted, 100.0));
    CHECK(lock.answer(a1, win_ns::LockAnswer::Granted, 100.0));
    CHECK(lock.state() == win_ns::LockState::Unlocked);
    CHECK(lock.draws_content());

    // NaN / Inf timestamps in input(), tick(), idle_for() must NOT poison last_input_sec_ or defeat idle relock!
    CHECK(lock.input(nan));
    CHECK(lock.input(inf));
    lock.tick(nan);
    lock.tick(inf);
    CHECK(lock.idle_for(nan) == 0.0);
    CHECK(lock.idle_for(inf) == 0.0);
    CHECK(lock.state() == win_ns::LockState::Unlocked);

    // Real elapsed time >= 15s still triggers idle relock!
    lock.tick(115.0);
    CHECK(lock.state() == win_ns::LockState::Locked);
    CHECK(lock.reason() == win_ns::LockReason::Idle);
}

void test_scroll_physics_nan_inf_adversarial() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    const double dnan = std::numeric_limits<double>::quiet_NaN();
    const double dinf = std::numeric_limits<double>::infinity();

    win_ns::ScrollPhysics sp;
    sp.set_bounds(100.0f, 500.0f);
    sp.set_offset(50.0f);
    CHECK(sp.offset() == 50.0f);

    // NaN / Inf inputs must never poison offset_ or velocity_.
    sp.set_offset(nan);
    sp.set_offset(inf);
    sp.scroll_by(nan);
    sp.scroll_by(-inf);
    sp.fling(nan);
    sp.fling(inf);
    sp.tick(dnan, false);
    sp.tick(dinf, false);
    sp.tick(-1.0, false);
    CHECK(std::isfinite(sp.offset()));
    CHECK(std::isfinite(sp.velocity()));
    CHECK(sp.offset() == 50.0f);

    sp.set_bounds(nan, nan);
    CHECK(std::isfinite(sp.offset()));
    CHECK(sp.max_offset() == 0.0f);
}

void test_terminal_tab_view_adversarial() {
    // 0x0 grid constructor & resize must clamp to 1x1 cleanly.
    win_ns::TerminalTabView tv(1u, 0u, 0u);
    CHECK(tv.cols() == 1u && tv.rows() == 1u);
    tv.resize(0u, 0u);
    CHECK(tv.cols() == 1u && tv.rows() == 1u);
    tv.resize(40u, 5u);

    // OOB line_text and cell_at must NEVER crash (ASan check).
    CHECK(tv.line_text(999999u).empty());
    CHECK(tv.line_text(std::numeric_limits<std::size_t>::max()).empty());
    CHECK(tv.cell_at(999u, 999u).ch == ' ');

    // CSI signed integer overflow UB regression: huge numeric params in H / J / m / K.
    tv.feed_output("\x1b[999999999999999999;999999999999999999H");
    tv.feed_output("\x1b[999999999999999999m");
    tv.feed_output("\x1b[999999999999999999J");
    tv.feed_output("\x1b[K");
    CHECK(tv.cursor_row() < tv.rows() && tv.cursor_col() < tv.cols());

    // Oversized CSI (> 4096 bytes) & oversized OSC (> 65536 bytes) must stay bounded and return to Ground.
    std::string huge_csi = "\x1b[";
    huge_csi.append(5000u, '1');
    huge_csi.push_back('m');
    tv.feed_output(huge_csi);

    std::string huge_osc = "\x1b]2;";
    huge_osc.append(70000u, 'A');
    huge_osc.push_back('\x07');
    tv.feed_output(huge_osc);
    CHECK(tv.title().size() <= 65536u);

    // UTF-8 multi-byte + control chars + NUL bytes + selection edge cases.
    tv.feed_output("\x1b[2J");
    std::string payload = "hello \xE2\x9C\x93 world";
    payload.push_back('\0');
    payload += "\x01\x02\x1f\r\nline2\tcol";
    tv.feed_output(payload);
    CHECK(!tv.find_matches("hello").empty());
    CHECK(tv.find_matches("").empty());

    // Selection with OOB line & col indices must never crash.
    tv.set_selection(99999u, 99999u, 100000u, 100000u);
    CHECK(tv.copy_selection().empty());
    tv.set_selection(0u, 99999u, 0u, 100000u);
    CHECK(tv.copy_selection().empty());
    tv.set_selection(0u, 0u, 0u, 5u);
    CHECK(tv.copy_selection() == "hello");

    // Handover restore with invalid parse_state enum, 0x0 size, and NaN scroll_offset.
    win_ns::TerminalHandoverState bad_ho = tv.export_handover(1u);
    bad_ho.cols = 0u;
    bad_ho.rows = 0u;
    bad_ho.cur_row = 99999u;
    bad_ho.cur_col = 99999u;
    bad_ho.parse_state = static_cast<win_ns::TerminalParseState>(255u);
    bad_ho.scroll_offset = std::numeric_limits<float>::quiet_NaN();
    tv.restore_handover(bad_ho);
    CHECK(tv.cols() == 1u && tv.rows() == 1u);
    CHECK(tv.cursor_row() == 0u && tv.cursor_col() == 0u);
    CHECK(std::isfinite(tv.scroll().offset()));
}

void test_ui_audio_engine_adversarial() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    // pack_cue with NaN / +Inf / -Inf / huge values must never trigger UB or return bogus cues.
    {
        win_ns::CueSpec s{};
        s.from_hz = nan;
        s.to_hz = inf;
        s.duration_ms = nan;
        s.gain = 0.5f;
        CHECK(win_ns::pack_cue(s).word == 0u);

        s.duration_ms = 50.0f;
        s.gain = nan;
        CHECK(win_ns::pack_cue(s).word == 0u);

        s.gain = inf;
        CHECK(win_ns::pack_cue(s).word == 0u);

        s.gain = 0.5f;
        s.duration_ms = inf;
        CHECK(win_ns::pack_cue(s).word == 0u);

        // Huge finite values clamp cleanly without UB.
        s.from_hz = 1e30f;
        s.to_hz = 1e30f;
        s.duration_ms = 1e30f;
        s.gain = 1e30f;
        s.notes = 255u;
        const win_ns::PackedCue p = win_ns::pack_cue(s);
        CHECK(p.word != 0u);
        const win_ns::CueSpec u = win_ns::unpack_cue(p);
        CHECK(u.from_hz == 65535.0f && u.to_hz == 65535.0f && u.duration_ms == 8191.0f && u.notes == 4u);
    }

    // UiAudioEngine: OOB CueSlot, locked suppression, NaN now_sec, and huge sample_rate.
    win_ns::UiAudioEngine audio;
    const auto bad_slot = static_cast<win_ns::CueSlot>(99u);
    audio.set_slot(bad_slot, win_ns::CueSpec{440.0f, 880.0f, 50.0f, 0.1f, 1u, false, 0.0f});
    CHECK(!audio.play(bad_slot, true, 1.0, 48000u));

    // Locked window suppresses audio completely.
    CHECK(!audio.play(win_ns::CueSlot::Send, false, 1.0, 48000u));
    CHECK(audio.suppressed_count() == 1u && audio.played_count() == 0u);

    // Valid play with NaN now_sec and sample_rate=0 (clamps to 8000).
    CHECK(audio.play(win_ns::CueSlot::Send, true, std::numeric_limits<double>::quiet_NaN(), 0u));
    CHECK(audio.played_count() == 1u);
}

}  // namespace

int main() {
    test_client_lock_adversarial();
    test_scroll_physics_nan_inf_adversarial();
    test_terminal_tab_view_adversarial();
    test_ui_audio_engine_adversarial();
    std::printf("app_window_input_adversarial_test: PASS (%d checks)\n", g_checks);
    return 0;
}
