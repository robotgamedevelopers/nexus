#include "fs.h"
#include "window_shell.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                               \
    do {                                                                          \
        ++g_checks;                                                               \
        if (!(expr)) {                                                            \
            ++g_failed;                                                           \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);          \
        }                                                                         \
    } while (0)

void test_viewport_resize_and_empty_shell_bounds() {
    window::WindowShell shell(window::ChromeConfig{}, window::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);

    // Render and input with 0 tabs and extreme viewports (0x0, 1x1, negative, NaN, +Inf, huge).
    const float nan_f = std::numeric_limits<float>::quiet_NaN();
    const float inf_f = std::numeric_limits<float>::infinity();
    const struct {
        window::FormFactor ff;
        float w;
        float h;
        window::SafeInsets safe;
    } cases[] = {
        {window::FormFactor::Desktop, 0.0f, 0.0f, {}},
        {window::FormFactor::Desktop, 1.0f, 1.0f, {}},
        {window::FormFactor::Desktop, -100.0f, -50.0f, {-5.0f, nan_f, inf_f, 10.0f}},
        {window::FormFactor::Desktop, nan_f, nan_f, {}},
        {window::FormFactor::Desktop, inf_f, inf_f, {}},
        {window::FormFactor::Desktop, 16384.0f, 16384.0f, {20.0f, 20.0f, 20.0f, 20.0f}},
        {window::FormFactor::Tablet, 0.0f, 1.0f, {}},
        {window::FormFactor::Phone, 1.0f, 0.0f, {44.0f, 34.0f, 0.0f, 0.0f}},
    };

    for (std::size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        shell.set_viewport(cases[i].ff, cases[i].w, cases[i].h, cases[i].safe);
        const auto m = shell.responsive_metrics();
        CHECK(std::isfinite(m.viewport_w) && m.viewport_w >= 100.0f);
        CHECK(std::isfinite(m.viewport_h) && m.viewport_h >= 100.0f);
        CHECK(std::isfinite(m.panel_width) && m.panel_width > 0.0f);
        CHECK(std::isfinite(m.content_left) && std::isfinite(m.content_right));
        (void)shell.render_active_frame(i + 1u);
        (void)shell.click(0.0f, 0.0f, static_cast<double>(i));
        (void)shell.click(-10.0f, -10.0f, static_cast<double>(i) + 0.1);
        (void)shell.click(99999.0f, 99999.0f, static_cast<double>(i) + 0.2);
        (void)shell.key_press(window::KeyEvent{window::KeyCode::Backspace}, static_cast<double>(i) + 0.3);
        (void)shell.key_press(window::KeyEvent{window::KeyCode::Enter}, static_cast<double>(i) + 0.4);
    }
}

void test_tab_strip_empty_close_last_and_out_of_range() {
    window::WindowShell shell(window::ChromeConfig{}, window::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);

    // Out-of-range operations on empty tab strip must fail cleanly without crashing.
    CHECK(!shell.select_tab(0u, 0.0).is_ok());
    CHECK(!shell.select_tab(9999u, 0.0).is_ok());
    CHECK(!shell.close_tab(9999u, 0.0).is_ok());
    std::uint64_t restored = 0u;
    CHECK(!shell.undo_close_tab(0.0, &restored).is_ok());
    CHECK(shell.tab_strip().tabs().empty());

    // Open 2 tabs, close active tab, close last tab, then undo-close.
    window::TabState t1;
    t1.tab_id = 10u;
    t1.session_id = 1u;
    t1.group = window::TabGroup::Ai;
    t1.title = "alpha";
    CHECK(shell.open_tab(t1).is_ok());

    window::TabState t2;
    t2.tab_id = 20u;
    t2.session_id = 2u;
    t2.group = window::TabGroup::Ai;
    t2.title = "beta";
    CHECK(shell.open_tab(t2).is_ok());
    CHECK(shell.select_tab(20u, 1.0).is_ok());
    CHECK(shell.tab_strip().active_tab_id() == 20u);

    // Duplicate tab_id must be refused.
    CHECK(!shell.open_tab(t2).is_ok());

    // Close active tab -> falls back to remaining tab 10.
    CHECK(shell.close_tab(20u, 2.0).is_ok());
    CHECK(shell.tab_strip().active_tab_id() == 10u);

    // Close last remaining tab -> active_tab_id becomes 0, render & input stay safe.
    CHECK(shell.close_tab(10u, 3.0).is_ok());
    CHECK(shell.tab_strip().tabs().empty());
    CHECK(shell.tab_strip().active_tab_id() == 0u);
    (void)shell.render_active_frame(10u);

    // Undo close restores tab 10.
    CHECK(shell.undo_close_tab(4.0, &restored).is_ok());
    CHECK(restored == 10u && shell.tab_strip().tabs().size() == 1u);

    // Corrupt / truncated handover must be refused cleanly.
    const store::Bytes good_ho = shell.save_handover();
    CHECK(!good_ho.empty());
    store::Bytes truncated(good_ho.begin(), good_ho.begin() + std::min<std::size_t>(good_ho.size(), 8u));
    CHECK(!shell.restore_handover(truncated).is_ok());
    CHECK(shell.restore_handover(good_ho).is_ok());
}

void test_utf8_secret_backspace_and_composer_draft_bounds() {
    window::WindowShell shell(window::ChromeConfig{}, window::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);

    window::TabState t;
    t.tab_id = 1u;
    t.session_id = 1u;
    t.group = window::TabGroup::Ai;
    t.title = "alpha";
    CHECK(shell.open_tab(t).is_ok());
    CHECK(shell.select_tab(1u, 0.0).is_ok());

    // Secret dialog multi-byte UTF-8 paste + codepoint-safe backspace (never mid-codepoint!).
    CHECK(shell.open_secret_prompt(1u, "alpha", "acct", "API_KEY").is_ok());
    // "a" (1B) + "é" (0xC3 0xA9, 2B) + "😀" (0xF0 0x9F 0x98 0x80, 4B) = 7 bytes
    const std::string utf8_secret = "a\xC3\xA9\xF0\x9F\x98\x80";
    CHECK(shell.paste_into_secret_dialog(utf8_secret).is_ok());
    CHECK(shell.secret_dialog().card().pill.secret_bytes.size() == 7u);

    // Backspace #1 removes 4-byte emoji cleanly -> "aé" (3 bytes).
    (void)shell.key_press(window::KeyEvent{window::KeyCode::Backspace}, 1.0);
    CHECK(shell.secret_dialog().card().pill.secret_bytes == "a\xC3\xA9");

    // Backspace #2 removes 2-byte "é" cleanly -> "a" (1 byte).
    (void)shell.key_press(window::KeyEvent{window::KeyCode::Backspace}, 2.0);
    CHECK(shell.secret_dialog().card().pill.secret_bytes == "a");

    // Backspace #3 removes "a" -> empty; extra backspace is a safe no-op.
    (void)shell.key_press(window::KeyEvent{window::KeyCode::Backspace}, 3.0);
    CHECK(shell.secret_dialog().card().pill.secret_bytes.empty());
    (void)shell.key_press(window::KeyEvent{window::KeyCode::Backspace}, 4.0);
    CHECK(shell.secret_dialog().card().pill.secret_bytes.empty());
    (void)shell.cancel_secret_dialog(false);

    // Composer draft with multi-byte UTF-8 and extreme caret/selection offsets under ASan/UBSan.
    window::WidgetTree tree;
    window::WidgetNode root;
    root.kind = window::WidgetKind::Column;
    const std::uint32_t root_id = tree.add_node(root);
    window::WidgetNode composer;
    composer.kind = window::WidgetKind::Composer;
    composer.session_id = 1u;
    (void)tree.add_node(composer, root_id);
    shell.set_panel_tree(0u, std::move(tree));

    auto& draft = shell.draft_for_session(1u);
    draft.text = "\xE3\x81\x93\xE3\x82\x93\xE3\x81\xAB\xE3\x81\xA1\xE3\x81\xAF \xF0\x9F\x9A\x80 caf\xC3\xA9";
    draft.caret = std::numeric_limits<std::size_t>::max();
    draft.selection_anchor = 999999u;
    (void)shell.render_active_frame(1u);

    const std::string expected_text = draft.text;
    const store::Bytes ho = shell.save_handover();
    CHECK(shell.restore_handover(ho).is_ok());
    CHECK(shell.draft_for_session(1u).text == expected_text);
}

void test_knight_rider_and_meter_rapid_transitions() {
    window::KnightRiderBar bar;
    window::AnimationPolicy anim;

    // Zero/negative/huge width & extreme agent counts (including UINT32_MAX clamping).
    bar.set_layout_policy(0.0f, 0.0f);
    bar.set_row_width(0.0f, 0.0f);
    bar.apply_sync_cursor(sync::CursorState::Busy, std::numeric_limits<std::uint32_t>::max());
    bar.tick(0.0, anim);
    CHECK(bar.state().look == sync::CursorLook::Pulse);
    CHECK(bar.state().lamp_count >= 1u);
    CHECK(std::isfinite(bar.state().lit_level));

    bar.set_layout_policy(66.666667f, 50.0f);
    bar.set_row_width(-100.0f, -2.0f);
    bar.tick(-5.0, anim);
    CHECK(std::isfinite(bar.state().lit_level));

    // Rapid transitions across every CursorState with zero, negative, tiny, and huge finite dt_sec.
    bar.set_row_width(900.0f, 1.0f);
    const sync::CursorState states[] = {
        sync::CursorState::None,
        sync::CursorState::Busy,
        sync::CursorState::Working,
        sync::CursorState::Down,
        sync::CursorState::Lost,
        sync::CursorState::Idle,
        sync::CursorState::Busy,
    };
    const double dts[] = {0.0, -0.5, 1e-9, 0.016, 1.0, 1e6};
    for (int iter = 0; iter < 10; ++iter) {
        for (const auto st : states) {
            bar.apply_sync_cursor(st, static_cast<std::uint32_t>((iter % 5) + 1));
            for (const double dt : dts) {
                anim.reduce_motion = (iter % 2 == 1);
                bar.tick(dt, anim);
                CHECK(std::isfinite(bar.state().lit_level));
                for (float lvl : bar.state().lamp_levels) {
                    CHECK(std::isfinite(lvl));
                }
            }
        }
    }

    // Meter & agents formatting on missing + extreme values.
    store::MemFs fs;
    std::unique_ptr<store::Store> st;
    CHECK(store::Store::open(fs, "win_edge_meter", store::OpenOptions{}, st).is_ok());

    sync::SessionCursorEngine cursor_eng(*st);
    CHECK(cursor_eng.open().is_ok());
    CHECK(cursor_eng.register_session("alpha", 1u, true).is_ok());

    sync::SessionMeter big_meter;
    big_meter.session_id = 1u;
    big_meter.harness = "antigravity";
    big_meter.model = "gemini-4-carbon";
    big_meter.context_used = 0u;
    big_meter.context_size = 0u;
    big_meter.input_tokens = std::numeric_limits<std::uint64_t>::max() / 4u;
    big_meter.output_tokens = std::numeric_limits<std::uint64_t>::max() / 4u;
    CHECK(cursor_eng.set_session_meter(big_meter).is_ok());

    sync::SessionAgentsRecord overflow_agents;
    overflow_agents.session_id = 1u;
    overflow_agents.harness = "antigravity";
    overflow_agents.total_agents = 5000u;
    overflow_agents.child_count = 4999u;
    overflow_agents.children.push_back(sync::ChildAgentRun{"w1", "gemini-4-carbon", "high"});
    CHECK(cursor_eng.set_session_agents(overflow_agents).is_ok());

    sync::MemoryChannelPair pair;
    sync::ServerSync srv(*st, pair.server_side());
    CHECK(srv.start().is_ok());
    sync::WindowSync win(pair.window_side(), sync::WindowOptions{"win-edge", 1u});
    CHECK(win.send_hello().is_ok());

    window::WindowShell shell(window::ChromeConfig{}, window::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    window::TabState tab;
    tab.tab_id = 1u;
    tab.session_id = 1u;
    tab.group = window::TabGroup::Ai;
    tab.title = "alpha";
    CHECK(shell.open_tab(tab).is_ok());
    for (int i = 0; i < 6; ++i) {
        (void)win.tick();
        (void)srv.tick();
        (void)win.tick();
        shell.sync_from_engine(win, sync::LinkPhase::Connected, 0u, 0.016, anim);
    }

    CHECK(!shell.format_usage_for_session(1u).empty());
    CHECK(!shell.format_agents_for_session(1u).empty());
    CHECK(!shell.format_usage_for_session(999u).empty());
    CHECK(!shell.format_agents_for_session(999u).empty());
}

}  // namespace

int main() {
    test_viewport_resize_and_empty_shell_bounds();
    test_tab_strip_empty_close_last_and_out_of_range();
    test_utf8_secret_backspace_and_composer_draft_bounds();
    test_knight_rider_and_meter_rapid_transitions();
    if (g_failed != 0) {
        std::fprintf(stderr, "app_window_shell_edge_test: %d/%d FAILED\n", g_failed, g_checks);
        return 1;
    }
    std::printf("app_window_shell_edge_test: %d/%d passed\n", g_checks, g_checks);
    return 0;
}
