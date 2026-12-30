#include "prompt_lines.h"
#include "window.h"

#include "fs.h"
#include "prompt_outbox.h"
#include "session_cursor.h"
#include "store.h"
#include "sync.h"
#include "reply_image_id.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace store_ns = nexus::app::store;
namespace sync_ns = nexus::app::sync;
using namespace nexus::app::window;

namespace {

std::atomic<int> g_checks{0};

void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(expr)                                        \
    do {                                                   \
        g_checks.fetch_add(1, std::memory_order_relaxed);  \
        if (!(expr)) fail_at(#expr, __LINE__);             \
    } while (false)

void pump(sync_ns::ServerSync& srv, sync_ns::WindowSync& win, int rounds = 8) {
    for (int i = 0; i < rounds; ++i) {
        CHECK(win.tick().is_ok());
        CHECK(srv.tick().is_ok());
        CHECK(win.tick().is_ok());
    }
}

std::vector<std::uint8_t> make_valid_png(std::uint32_t w, std::uint32_t h, std::size_t extra_bytes = 64) {
    std::vector<std::uint8_t> b(24 + extra_bytes, 0xAB);
    const std::uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    for (int i = 0; i < 8; ++i) b[static_cast<std::size_t>(i)] = sig[i];
    b[12] = 'I'; b[13] = 'H'; b[14] = 'D'; b[15] = 'R';
    b[16] = static_cast<std::uint8_t>((w >> 24) & 0xFF);
    b[17] = static_cast<std::uint8_t>((w >> 16) & 0xFF);
    b[18] = static_cast<std::uint8_t>((w >> 8) & 0xFF);
    b[19] = static_cast<std::uint8_t>(w & 0xFF);
    b[20] = static_cast<std::uint8_t>((h >> 24) & 0xFF);
    b[21] = static_cast<std::uint8_t>((h >> 16) & 0xFF);
    b[22] = static_cast<std::uint8_t>((h >> 8) & 0xFF);
    b[23] = static_cast<std::uint8_t>(h & 0xFF);
    return b;
}

void test_session_menu_renders_and_selects_visible_rows() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "menu", store_ns::OpenOptions{}, store).is_ok());
    auto project = [&](std::uint64_t id, sync_ns::Activity activity, std::string name, bool credits_out = false) {
        auto tx = store->begin();
        const auto key = std::to_string(id);
        sync_ns::SessionCursorRecord record{id, "Emma", activity, 1, credits_out};
        CHECK(tx->put("session_cursor", key, sync_ns::encode_session_cursor_record(record)).is_ok());
        if (!name.empty()) {
            CHECK(tx->put(sync_ns::kKindSessionName, key, store_ns::Bytes(name.begin(), name.end())).is_ok());
        }
        CHECK(tx->commit().is_ok());
    };
    project(13, sync_ns::Activity::Working, "Working row");
    project(12, sync_ns::Activity::Down, "Broken row");
    project(11, sync_ns::Activity::Idle, "");
    project(10, sync_ns::Activity::Idle, "Out of credits", true);

    sync_ns::MemoryChannelPair ch;
    sync_ns::ServerSync server(*store, ch.server_side());
    CHECK(server.start().is_ok());
    sync_ns::WindowOptions opts;
    opts.client_id = "menu-window";
    sync_ns::WindowSync replica(ch.window_side(), opts);
    CHECK(replica.send_hello().is_ok());
    pump(server, replica);

    ChromeConfig chrome;
    WindowShell shell(chrome, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Desktop, 540.0f, 340.0f);
    TabState dashboard;
    dashboard.tab_id = 1;
    dashboard.group = TabGroup::Dashboard;
    dashboard.title = "Dashboard";
    CHECK(shell.open_tab(dashboard).is_ok());
    TabState ai;
    ai.tab_id = 2;
    ai.title = "Emma";
    ai.session_id = 11;
    CHECK(shell.open_tab(ai).is_ok());
    CHECK(shell.set_tab_sessions(2, {13, 12, 11, 10}).is_ok());
    CHECK(shell.select_tab(1, 0).is_ok());

    WidgetTree tree;
    WidgetNode root;
    root.kind = WidgetKind::Column;
    const auto root_id = tree.add_node(std::move(root));
    WidgetNode prompt;
    prompt.kind = WidgetKind::Composer;
    prompt.focusable = true;
    const auto prompt_id = tree.add_node(std::move(prompt), root_id);
    shell.set_panel_tree(1, std::move(tree));
    shell.renderer().set_prompt_widget_id(prompt_id);
    auto& draft = shell.draft_for_session(13);
    draft.text = "Draft belongs to 13";
    draft.caret = draft.text.size();

    auto render = [&] { return shell.render_active_frame(1, &replica, "Untitled", true); };
    auto command_by_text = [](const RenderedFrame& frame, std::string_view text) -> const DrawCmd* {
        for (std::size_t i = 0; i < frame.cmd_count; ++i) {
            if (frame.cmds[i].text == text) return &frame.cmds[i];
        }
        return nullptr;
    };
    auto has_color_in_row = [](const RenderedFrame& frame, Rect row, std::uint32_t rgba) {
        for (std::size_t i = 0; i < frame.cmd_count; ++i) {
            const auto& cmd = frame.cmds[i];
            if (cmd.kind == DrawCmdKind::RoundedRect && cmd.rgba == rgba && cmd.rect.y >= row.y &&
                cmd.rect.y + cmd.rect.h <= row.y + row.h) return true;
        }
        return false;
    };

    const auto strip = shell.tab_strip().compute_layout(chrome, 540.0f, {}, FormFactor::Desktop);
    const auto tab = strip.tabs[1];
    const auto initial = render();
    CHECK(command_by_text(initial, "Emma"));
    CHECK(!command_by_text(initial, "Working row"));
    CHECK(shell.click(tab.x + 5, tab.y + 5, 1).action_id == "tab.select");
    CHECK(shell.click(tab.x + 5, tab.y + 5, 2, false, true).action_id == "session.open");
    CHECK(shell.pending_session(2) == 0);
    const auto menu = render();
    const auto* work = command_by_text(menu, "Working row");
    const auto* broke = command_by_text(menu, "Broken row");
    const auto* idle = command_by_text(menu, "Untitled");
    const auto* credits = command_by_text(menu, "Out of credits");
    const auto* mark = command_by_text(menu, "✓");
    CHECK(work && broke && idle && credits && mark);
    CHECK(work->rect.y == tab.y + tab.h + 4.0f);
    CHECK(work->rect.y < broke->rect.y && broke->rect.y < idle->rect.y && idle->rect.y < credits->rect.y);
    CHECK(mark->rect.y == idle->rect.y);
    CHECK(has_color_in_row(menu, work->rect, 0x86C5FFFFu));
    CHECK(has_color_in_row(menu, broke->rect, 0xEA3D38FFu));
    CHECK(has_color_in_row(menu, idle->rect, 0x777777FFu));
    CHECK(has_color_in_row(menu, credits->rect, 0x777777FFu));     // out of credits at rest is grey, as any stop (v1.0.80)
    const auto work_point = work->rect;
    const auto broken_point = broke->rect;
    shell.move_session_menu_pointer(broken_point.x + 2, broken_point.y + 3);
    CHECK(shell.pending_session(2) == 12);
    CHECK(shell.tab_strip().active_tab()->session_id == 11);
    CHECK(has_color_in_row(render(), broken_point, 0x86C5FF80u));

    (void)shell.click(work_point.x + 2, work_point.y + 3, 3, false, true);
    shell.release_session_menu_pointer(broken_point.x + 2, broken_point.y + 3, 4);
    CHECK(shell.tab_strip().active_tab()->session_id == 11);
    (void)shell.click(work_point.x + 2, work_point.y + 3, 5, false, true);
    shell.release_session_menu_pointer(work_point.x + 2, work_point.y + 3, 6);
    CHECK(shell.tab_strip().active_tab()->session_id == 13);
    auto picked = render();
    CHECK(!command_by_text(picked, "Working row"));
    CHECK(command_by_text(picked, "Draft belongs to 13"));

    CHECK(shell.step_session(2, 1).is_ok());
    auto keyed = render();
    CHECK(has_color_in_row(keyed, broken_point, 0x86C5FF80u));
    CHECK(shell.click(530, 270, 8).action_id == "session.dismiss");
    CHECK(shell.tab_strip().active_tab()->session_id == 13);
    CHECK(shell.step_session(2, 1).is_ok());
    CHECK(command_by_text(render(), "Broken row"));
    (void)shell.click(broken_point.x + 2, broken_point.y + 3, 9, false, true);
    CHECK(shell.set_tab_sessions(2, {13, 11, 10}).is_ok());
    shell.release_session_menu_pointer(broken_point.x + 2, broken_point.y + 3, 10);
    CHECK(shell.tab_strip().active_tab()->session_id == 13);
    CHECK(!command_by_text(render(), "Broken row"));
}

void test_chrome_tabs_groups_drag_pips_undo_and_responsive() {
    ChromeConfig cfg;
    CHECK(cfg.tab_style.height == 52.0f);
    CHECK(cfg.tab_style.tab_height == 42.0f);

    TabStrip strip;
    CHECK(strip.validate_config(cfg).is_ok());

    // Add tabs out of order: verify canonical group order (Dashboard -> Ai -> Terminal).
    auto mk_tab = [](std::uint64_t id, std::uint64_t sid, TabGroup g, std::string title, bool closable = true) {
        TabState t;
        t.tab_id = id;
        t.session_id = sid;
        t.group = g;
        t.title = std::move(title);
        t.closable = closable;
        return t;
    };
    CHECK(strip.add_tab(mk_tab(30, 300, TabGroup::Terminal, "zsh")).is_ok());
    CHECK(strip.add_tab(mk_tab(20, 200, TabGroup::Ai, "Emma")).is_ok());
    CHECK(strip.add_tab(mk_tab(10, 100, TabGroup::Dashboard, "Sprint", false)).is_ok());
    CHECK(strip.add_tab(mk_tab(21, 201, TabGroup::Ai, "Rowan")).is_ok());
    CHECK(strip.tabs().size() == 4);
    CHECK(strip.tabs()[0].tab_id == 10 && strip.tabs()[0].group == TabGroup::Dashboard);
    CHECK(strip.tabs()[1].tab_id == 20 && strip.tabs()[1].group == TabGroup::Ai);
    CHECK(strip.tabs()[2].tab_id == 21 && strip.tabs()[2].group == TabGroup::Ai);
    CHECK(strip.tabs()[3].tab_id == 30 && strip.tabs()[3].group == TabGroup::Terminal);

    // Non-closable dashboard tab cannot be closed; AI/Terminal tabs support close + undo-close stack.
    CHECK(strip.close_tab(10).code() == store_ns::Status::Code::Refused);
    CHECK(strip.set_tab_activity(21, 3, 2).is_ok());
    CHECK(strip.set_tab_draft(21, "keep draft!", 142.5f, 2, 7).is_ok());

    const StripLayout desktop_lay = strip.compute_layout(cfg, 1280.0f, SafeInsets{}, FormFactor::Desktop);
    CHECK(desktop_lay.visible);
    CHECK(std::abs(desktop_lay.strip_height - 52.0f) < 0.01f);
    CHECK(std::abs(desktop_lay.pill_height - 42.0f) < 0.01f);
    CHECK(std::abs(desktop_lay.header_height - 55.0f) < 0.01f);
    CHECK(desktop_lay.show_clock);
    CHECK(!desktop_lay.show_plus);
    CHECK(desktop_lay.tabs[2].working && desktop_lay.tabs[2].unread);
    CHECK(desktop_lay.tabs[2].working_agents == 3 && desktop_lay.tabs[2].unread_count == 2);

    // Drag/reorder within Ai group: drag Rowan (tab 21) left past Emma's midpoint -> swaps to idx 1!
    const float r_x = desktop_lay.tabs[2].x + 20.0f;
    strip.begin_drag(21, r_x, cfg, 1280.0f, SafeInsets{});
    CHECK(strip.drag_state().active && !strip.drag_state().armed);
    strip.update_drag(desktop_lay.tabs[1].x + 2.0f, cfg, 1280.0f, SafeInsets{});
    CHECK(strip.drag_state().armed);
    const StripLayout dragging_lay = strip.compute_layout(cfg, 1280.0f, SafeInsets{}, FormFactor::Desktop);
    CHECK(dragging_lay.show_drop_marker);
    CHECK(strip.commit_drag().is_ok());
    CHECK(strip.tabs()[1].tab_id == 21);
    CHECK(strip.tabs()[2].tab_id == 20);
    CHECK(strip.active_tab_id() == 21);

    // Drag cancel (Escape) leaves order untouched.
    strip.begin_drag(20, desktop_lay.tabs[2].x + 10.0f, cfg, 1280.0f, SafeInsets{});
    strip.update_drag(desktop_lay.tabs[1].x, cfg, 1280.0f, SafeInsets{});
    strip.cancel_drag();
    CHECK(!strip.drag_state().active);
    CHECK(strip.tabs()[1].tab_id == 21);

    // Close & Undo-Close Tab stack preserves draft & scroll!
    CHECK(strip.close_tab(21).is_ok());
    CHECK(strip.tabs().size() == 3);
    std::uint64_t restored = 0;
    CHECK(strip.undo_close_tab(&restored).is_ok());
    CHECK(restored == 21);
    CHECK(strip.tabs().size() == 4);
    CHECK(strip.tabs()[1].tab_id == 21);
    CHECK(strip.tabs()[1].draft_text == "keep draft!");
    CHECK(std::abs(strip.tabs()[1].scroll_y - 142.5f) < 0.01f);

    // Responsive Tablet (iPadOS: no clock per R014, "+" shown, >= 44pt targets) & Phone (PTT voice bar, back bar, >= 44pt).
    cfg.is_ipados = true;
    const ResponsiveMetrics tab_m =
        compute_responsive_metrics(cfg, FormFactor::Tablet, 820.0f, 1180.0f, SafeInsets{24, 0, 20, 0}, false, false);
    CHECK(!tab_m.show_clock);
    CHECK(tab_m.show_tab_strip);
    CHECK(tab_m.min_target_pt >= 44.0f);
    CHECK(tab_m.reply_width_percent == 100.0f);
    const StripLayout ipad_lay = strip.compute_layout(cfg, 820.0f, SafeInsets{24, 0, 20, 0}, FormFactor::Tablet);
    CHECK(!ipad_lay.show_clock);
    CHECK(ipad_lay.show_plus);
    CHECK(ipad_lay.pill_height >= 44.0f);

    const ResponsiveMetrics phone_m =
        compute_responsive_metrics(cfg, FormFactor::Phone, 390.0f, 844.0f, SafeInsets{59, 0, 34, 0}, true, true);
    CHECK(!phone_m.show_tab_strip);
    CHECK(phone_m.show_phone_back_bar);
    CHECK(phone_m.show_voice_bar);
    CHECK(phone_m.min_target_pt >= 44.0f);
    CHECK(phone_m.phone_back_bar_h >= 44.0f);
    CHECK(phone_m.voice_bar_h >= 44.0f);
    CHECK(!phone_m.focus_prompt_each_frame);
}

void test_pending_dash_perimeter_snapping_all_64_steps() {
    for (int w : {140, 240, 380, 520}) {
        for (int h : {48, 84, 160}) {
            const float stroke = 2.0f;
            const float rad = 12.0f;
            const float dash_u = 3.0f;
            const float gap_u = 2.0f;
            const PendingDashPattern p0 = compute_pending_dash_pattern(
                static_cast<float>(w), static_cast<float>(h), stroke, rad, dash_u, gap_u, 0);
            CHECK(p0.draw && p0.dashed);
            CHECK(p0.count >= 1.0f);
            // Centerline perimeter equals integer N * period cleanly (zero partial stub dash / pinch gap!).
            CHECK(std::abs(p0.count * p0.period - p0.perimeter) < 1e-2f);
            CHECK(std::abs((p0.dash + p0.gap) - p0.period) < 1e-3f);
            for (unsigned step = 0; step < 64; ++step) {
                const PendingDashPattern ps = compute_pending_dash_pattern(
                    static_cast<float>(w), static_cast<float>(h), stroke, rad, dash_u, gap_u, step);
                CHECK(ps.count == p0.count);
                CHECK(std::abs(ps.dash_offset - (-ps.period * static_cast<float>(step) / 64.0f)) < 1e-4f);
            }
        }
    }
}


// v1 #1206 (v1.0.58): one-symbol inline math ($\to$) draws as its character anywhere in a text step,
// not only at its end. Ported from v1 tests/window/test_chat_links.cpp latexSymbols, adapted to v2's
// broader inline-math rendering (docs/ui-spec 4.4.10): currency and code keep their bytes.
void test_inline_math_symbol_anywhere_1206() {
    const auto drawn = [](const std::string& md) {
        auto blocks = parse_transcript_markdown(99, md, false, false);
        return blocks.empty() ? std::string() : blocks.front().rendered_text;
    };
    CHECK(drawn("strictly in reverse order: Frontier $\\to$ Heavy $\\to$ Pro $\\to$ Flash.") ==
          "strictly in reverse order: Frontier → Heavy → Pro → Flash.");
    CHECK(drawn("$\\rightarrow$ $\\leftarrow$ $\\gets$ $\\leftrightarrow$ $\\Rightarrow$ $\\times$ $\\le$ $\\leq$ $\\ge$ $\\geq$ "
                "$\\ne$ $\\neq$ $\\approx$ $\\pm$ $\\cdot$ $\\infty$") == "→ ← ← ↔ ⇒ × ≤ ≤ ≥ ≥ ≠ ≠ ≈ ± · ∞");
    CHECK(drawn("It costs $5 and $10 today.") == "It costs $5 and $10 today.");
    CHECK(drawn("Write `$\\to$` for an arrow.") == "Write `$\\to$` for an arrow.");
    CHECK(drawn("Unknown $\\foo$ and $x$ stay.") == "Unknown $\\foo$ and $x$ stay.");
    auto person = parse_transcript_markdown(99, "a $\\to$ b", true, false);
    CHECK(person.size() == 1 && person.front().rendered_text == "a $\\to$ b");
    auto person_display = parse_transcript_markdown(99, "$$ \\to $$", true, false);
    CHECK(person_display.size() == 1 && person_display.front().kind != TranscriptBlockKind::MathDisplay &&
          person_display.front().rendered_text == "$$ \\to $$");
    auto fenced = parse_transcript_markdown(99, "```\na $\\to$ b\n```", false, false);
    CHECK(fenced.size() == 1 && fenced.front().kind == TranscriptBlockKind::CodeBlock &&
          fenced.front().rendered_text == "a $\\to$ b");
}


void test_transcript_parse_blocks_desktop_port() {
    const auto one = [](const std::string& md, bool person = false, bool held = false) {
        return parse_transcript_markdown(7, md, person, held);
    };
    auto quote = one("> hello world");
    CHECK(quote.size() == 1 && quote[0].kind == TranscriptBlockKind::Quote && quote[0].rendered_text == "hello world");
    auto bullet = one("- buy milk");
    CHECK(bullet.size() == 1 && bullet[0].kind == TranscriptBlockKind::ListItem && bullet[0].rendered_text == "buy milk");
    auto ordered = one("1. first");
    CHECK(ordered.size() == 1 && ordered[0].kind == TranscriptBlockKind::ListItem && ordered[0].rendered_text == "first");
    auto ordered_paren = one("12) twelfth");
    CHECK(ordered_paren.size() == 1 && ordered_paren[0].kind == TranscriptBlockKind::ListItem &&
          ordered_paren[0].rendered_text == "twelfth");
    auto not_ordered = one("2026.5 is not a list");
    CHECK(not_ordered.size() == 1 && not_ordered[0].kind == TranscriptBlockKind::Paragraph);
    auto multi = one("# T\n\n> q\n\n- a\n\nplain");
    CHECK(multi.size() == 4 && multi[0].kind == TranscriptBlockKind::Heading &&
          multi[1].kind == TranscriptBlockKind::Quote && multi[2].kind == TranscriptBlockKind::ListItem &&
          multi[3].kind == TranscriptBlockKind::Paragraph);
    CHECK(multi[0].entry_id == 7 && multi[3].block_index == 3);
    auto held = one("hi\n> q\n- a", false, true);
    CHECK(held.size() == 3 && held[0].queued_or_held && held[1].queued_or_held && held[2].queued_or_held);
    auto soft = one("line1\nline2");
    CHECK(soft.size() == 1 && soft[0].rendered_text == "line1 line2" && soft[0].raw_markdown == "line1\nline2");
    auto soft_split = one("a\n\nb");
    CHECK(soft_split.size() == 2);
    auto soft_person = one("line1\nline2", true);
    CHECK(soft_person.size() == 2);
    auto quotes = one("> q1\n> q2");
    CHECK(quotes.size() == 1 && quotes[0].rendered_text == "q1 q2");
    auto nested = one(">> deep");
    CHECK(nested.size() == 1 && nested[0].rendered_text == "deep");
    auto nested_bare = one(">>>x");
    CHECK(nested_bare.size() == 1 && nested_bare[0].rendered_text == "x");
    auto person_quotes = one("> a\n> b", true);
    CHECK(person_quotes.size() == 2 && person_quotes[0].rendered_text == "a" && person_quotes[1].rendered_text == "b");
}

void test_knight_rider_nonfinite_dt_desktop_port() {
    KnightRiderBar bar;
    bar.apply_sync_cursor(sync_ns::CursorState::Busy, 2);
    AnimationPolicy anim;
    bar.tick(0.050, anim);
    const float scan_before = bar.state().scan_pos;
    bar.tick(std::numeric_limits<double>::quiet_NaN(), anim);
    bar.tick(std::numeric_limits<double>::infinity(), anim);
    CHECK(std::isfinite(bar.state().scan_pos));
    CHECK(bar.state().scan_pos == scan_before);
    bar.tick(0.050, anim);
    CHECK(std::isfinite(bar.state().lit_level));
    for (float level : bar.state().lamp_levels) CHECK(std::isfinite(level));
}

void test_ordered_list_viewport() {
    SessionTranscript transcript;
    HideModeConfig filter;
    transcript.append_streaming_ai(13, "1. first\n12) `twelfth`\n15. $\\to$\n2026.5");
    (void)transcript.viewport(filter, 480, 160);
    CHECK(transcript.viewport_line_kind(0) == TranscriptBlockKind::ListItem);
    CHECK(transcript.viewport_line(0) == "1. first");
    CHECK(transcript.viewport_line(1) == "12) twelfth");
    CHECK(transcript.viewport_line(2) == "15. →");
    CHECK(transcript.viewport_line_kind(3) == TranscriptBlockKind::Paragraph);
    transcript.finish_ai_turn(13);
    (void)transcript.viewport(filter, 480, 160);
    CHECK(transcript.viewport_line(1) == "12) twelfth");
    CHECK(transcript.viewport_line(2) == "15. →");
}

void test_viewport_soft_break_joins_desktop_port() {
    SessionTranscript tx;
    HideModeConfig filter;
    SessionTranscript live;
    live.append_streaming_ai(1, "one  \n  tw");
    (void)live.viewport(filter, 480, 160);
    CHECK(live.viewport_line(0) == "one tw");
    live.append_streaming_ai(1, "o\n> a\n> b");
    (void)live.viewport(filter, 480, 160);
    CHECK(live.viewport_entry(0).second == "one two\n│ a b");
    live.append_streaming_ai(1, "c\n> def");
    (void)live.viewport(filter, 480, 160);
    CHECK(live.viewport_entry(0).second == "one two\n│ a bc def");
    live.finish_ai_turn(1);
    (void)live.viewport(filter, 480, 160);
    CHECK(live.viewport_entry(0).second == "one two\n│ a bc def");
    // Reclassifying a partial list marker must undo the previous soft join.
    for (float width : {8.0f, 24.0f, 480.0f}) {
        SessionTranscript growing;
        std::string source;
        for (auto delta : {"abc\r\n1", ". item\nplain\n", "line\n> q", "\n> r", "\n\nend"}) {
            source += delta;
            growing.append_streaming_ai(2, delta);
            SessionTranscript fresh;
            fresh.append_streaming_ai(2, source);
            fresh.finish_ai_turn(2);
            const auto view = growing.viewport(filter, width, 160);
            CHECK(view.line_count == fresh.viewport(filter, width, 160).line_count);
            CHECK(growing.viewport_entry(0).second == fresh.viewport_entry(0).second);
            for (std::size_t row = 0; row < view.line_count; ++row)
                CHECK(growing.viewport_line(row) == fresh.viewport_line(row));
        }
    }
    tx.append_streaming_ai(31, "line one\nline two\n\n> quoted one\n> quoted two\n");
    tx.finish_ai_turn(31);
    tx.append_person_message("person one\nperson two");
    (void)tx.viewport(filter, 480, 160);
    CHECK(tx.viewport_line(0) == "line one line two");
    CHECK(tx.viewport_line(1) == "");
    CHECK(tx.viewport_line(2) == "│ quoted one quoted two");
    // Entries settled after the AI turn stay joined on re-index; person lines stay split.
    CHECK(tx.viewport_line(3) == ""); // the settled entry's trailing newline row, as before
    CHECK(tx.viewport_line(4) == "person one");
    CHECK(tx.viewport_line(5) == "person two");
}

void test_transcript_slot_rich_display_and_search_offsets() {
    SessionTranscript transcript;
    HideModeConfig filter;
    transcript.set_scroll_y(0);
    transcript.append_person_message("literal $\\gets$");
    transcript.append_streaming_ai(27, "# Bounds\n- $a \\leq b$\n"
                                      "~~~~cpp\n\t$\\gets$\n~~~\n~~~~\n"
                                      "Use ``a ` $\\to$`` then $\\to$.");
    const auto first = transcript.viewport(filter, 480, 160);
    CHECK(first.line_count == 6);
    CHECK(transcript.viewport_line(0) == "literal $\\gets$");
    CHECK(transcript.viewport_line(1) == "Bounds");
    CHECK(transcript.viewport_line(2) == "• a ≤ b");
    CHECK(transcript.viewport_line(3) == "    $\\gets$");
    CHECK(transcript.viewport_line(4) == "~~~");
    CHECK(transcript.viewport_line(5) == "Use a ` $\\to$ then →.");
    CHECK(transcript.viewport_line_kind(1) == TranscriptBlockKind::Heading);
    CHECK(transcript.viewport_line_kind(3) == TranscriptBlockKind::CodeBlock);

    const auto [entry, displayed] = transcript.viewport_entry(1);
    CHECK(entry != 0);
    CHECK(displayed.find("~~~~") == displayed.npos);
    for (std::size_t row = 1; row < first.line_count; ++row) {
        const auto range = transcript.viewport_line_range(row);
        CHECK(range.entry_id == entry);
        CHECK(displayed.substr(range.begin, range.end - range.begin) == transcript.viewport_line(row));
    }
    transcript.append_streaming_ai(27, " $\\gets$");
    (void)transcript.viewport(filter, 480, 160);
    CHECK(transcript.viewport_line(5) == "Use a ` $\\to$ then →. ←");
    transcript.finish_ai_turn(27);
    (void)transcript.viewport(filter, 480, 160);
    CHECK(transcript.viewport_line(5) == "Use a ` $\\to$ then →. ←");
}

void test_workspace_relative_image_fallback() {
    const auto blocks = parse_transcript_markdown(77,
        "Before\n![Triangle](./work/triangle.png)\nAfter\n"
        "![](images/plot.png)\n![Outside](../outside.png)\n",
        false, false);
    CHECK(blocks.size() == 5);
    CHECK(blocks[0].rendered_text == "Before");
    CHECK(blocks[1].kind == TranscriptBlockKind::ImageFallback);
    CHECK(blocks[1].rendered_text == "Triangle (./work/triangle.png)");
    CHECK(blocks[1].image_key.empty() && blocks[1].image_blob_id.empty());
    CHECK(blocks[2].rendered_text == "After");
    CHECK(blocks[3].kind == TranscriptBlockKind::ImageFallback);
    CHECK(blocks[3].rendered_text == "images/plot.png");
    CHECK(blocks[4].kind == TranscriptBlockKind::ImageFallback);
    CHECK(blocks[4].rendered_text == "Outside (../outside.png)");

    const auto unchanged = [](std::string_view text, bool from_person = false) {
        const auto parsed = parse_transcript_markdown(77, text, from_person, false);
        CHECK(parsed.size() == 1);
        CHECK(parsed[0].kind == TranscriptBlockKind::Paragraph);
        CHECK(parsed[0].rendered_text == text);
    };
    unchanged("![Private](https://example.test/file.png)");
    unchanged("![Triangle](./work/triangle.png)", true);
    unchanged("![Triangle](./work/triangle");

    SessionTranscript transcript;
    const HideModeConfig filter;
    transcript.set_scroll_y(0);
    transcript.append_streaming_ai(27, "![Triangle](./work/triangle.png)");
    (void)transcript.viewport(filter, 480, 160);
    CHECK(transcript.viewport_line(0) == "Triangle (./work/triangle.png)");
    transcript.finish_ai_turn(27);

    SessionTranscript reopened;
    reopened.restore_handover(transcript.export_handover());
    (void)reopened.viewport(filter, 480, 160);
    CHECK(reopened.viewport_line(0) == "Triangle (./work/triangle.png)");
    CHECK(reopened.viewport_line_kind(0) == TranscriptBlockKind::ImageFallback);
}

void test_reply_image_poster_viewport_geometry() {
    const HideModeConfig filter;
    const auto image = make_valid_png(64, 48);
    constexpr float line_height = SessionTranscript::kViewportLineHeight;
    WindowShell shell({}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Desktop, 400, 240);
    TabState tab;
    tab.tab_id = 10;
    tab.session_id = 100;
    tab.group = TabGroup::Ai;
    tab.title = "Poster fixture";
    CHECK(shell.open_tab(tab).is_ok());
    CHECK(shell.select_tab(tab.tab_id, 0).is_ok());
    auto& transcript = shell.transcript_for_session(tab.session_id);
    transcript.set_scroll_y(0);
    transcript.append_streaming_ai(27, "Before\n![Plot](/plot.png)\nAfter");
    transcript.finish_ai_turn(27);

    const auto fallback = transcript.viewport(filter, 160, 60);
    CHECK(fallback.line_count == 3 && fallback.max_scroll_y == 0);
    CHECK(transcript.viewport_line(0) == "Before");
    CHECK(transcript.viewport_line(1) == "Plot (/plot.png)");
    CHECK(transcript.viewport_line(2) == "After");
    const std::string expected_text(transcript.viewport_entry(0).second);
    const auto fallback_range = transcript.viewport_line_range(1);
    CHECK(transcript.viewport_poster_size(1).second == 0);
    CHECK(transcript.viewport_line_top(2) == 2 * line_height);

    CHECK(!transcript.preload_reply_image("/plot.png", {'b', 'a', 'd'}));
    CHECK(transcript.viewport(filter, 160, 60).max_scroll_y == 0);
    CHECK(transcript.preload_reply_image("/plot.png", image));

    const auto poster = transcript.viewport(filter, 160, 60);
    const auto [width, height] = transcript.viewport_poster_size(1);
    CHECK(width == 64 && height == 48);
    CHECK(poster.line_count == fallback.line_count);
    CHECK(transcript.viewport_line(1) == "Plot (/plot.png)");
    CHECK(transcript.viewport_entry(0).second == expected_text);
    const auto poster_range = transcript.viewport_line_range(1);
    CHECK(poster_range.entry_id == fallback_range.entry_id);
    CHECK(poster_range.begin == fallback_range.begin && poster_range.end == fallback_range.end);
    CHECK(transcript.viewport_line_top(1) == line_height);
    const float after_top = transcript.viewport_line_top(2);
    CHECK(after_top >= 2 * line_height + height);
    CHECK(poster.max_scroll_y == after_top + line_height - 60);
    CHECK(poster.end_line == 2);
    CHECK(transcript.viewport_line_at(after_top - 1) == 1);
    CHECK(transcript.viewport_line_at(std::nextafter(static_cast<double>(after_top), 0.0)) == 1);
    CHECK(transcript.viewport_line_at(after_top) == 2);
    CHECK(transcript.begin_viewport_selection(0, 0));
    transcript.extend_viewport_selection(2, 40);
    CHECK(transcript.copy_viewport_selection().plain_text == expected_text);
    transcript.clear_viewport_selection();

    transcript.set_scroll_y(2 * line_height + 1);
    const auto scrolled = transcript.viewport(filter, 160, 60);
    CHECK(scrolled.first_line == 1 && scrolled.end_line == 3);
    transcript.jump_to_latest();
    const auto latest = transcript.viewport(filter, 160, 60);
    CHECK(latest.scroll_y == latest.max_scroll_y && latest.end_line == 3);

    transcript.set_scroll_y(0);
    WidgetTree tree;
    WidgetNode column;
    column.kind = WidgetKind::Column;
    const auto root = tree.add_node(column);
    WidgetNode slot;
    slot.kind = WidgetKind::Scroll;
    slot.session_transcript = true;
    slot.style.flex_grow = 1;
    (void)tree.add_node(slot, root);
    shell.set_panel_tree(0, std::move(tree));
    const auto frame = shell.render_active_frame();
    const DrawCmd* before = nullptr;
    const DrawCmd* label = nullptr;
    const DrawCmd* poster_draw = nullptr;
    const DrawCmd* after = nullptr;
    for (std::size_t i = 0; i < frame.cmd_count; ++i) {
        const auto& command = frame.cmds[i];
        if (command.kind == DrawCmdKind::RoundedRect && command.rect.w == width && command.rect.h == height) {
            CHECK(poster_draw == nullptr);
            poster_draw = &command;
        }
        if (command.kind != DrawCmdKind::TranscriptLine) continue;
        if (command.text == "Before") before = &command;
        if (command.text == "Plot (/plot.png)") label = &command;
        if (command.text == "After") after = &command;
    }
    CHECK(before && label && poster_draw && after);
    CHECK(label->rect.y - before->rect.y == line_height);
    CHECK(after->rect.y - before->rect.y == after_top);
    CHECK(poster_draw->widget_id == label->widget_id);
    CHECK(poster_draw->rect.y >= label->rect.y + label->rect.h);
    CHECK(poster_draw->rect.y + poster_draw->rect.h <= after->rect.y);

    SessionTranscript ineligible;
    CHECK(ineligible.preload_reply_image("/plot.png", image));
    CHECK(!ineligible.preload_reply_image("./plot.png", image));
    ineligible.append_person_message("![Plot](/plot.png)");
    ineligible.append_streaming_ai(28, "![Relative](./plot.png)");
    ineligible.finish_ai_turn(28);
    const auto unchanged = ineligible.viewport(filter, 480, 60);
    CHECK(unchanged.line_count == 2 && unchanged.max_scroll_y == 0);
    CHECK(ineligible.viewport_line(0) == "![Plot](/plot.png)");
    CHECK(ineligible.viewport_line(1) == "Relative (./plot.png)");
    CHECK(ineligible.viewport_poster_size(0).second == 0);
    CHECK(ineligible.viewport_poster_size(1).second == 0);
}

// A reply image's blob id names its session (reply-image:<session>:<path>), from the transcript the
// shell keeps for that session; and the server's refusal (a code) reaches the image's slot, so the
// window can say why the image is missing instead of waiting on it for ever.
void test_reply_image_blob_names_session_and_refusal_reaches_slot() {
    WindowShell shell;
    SessionTranscript& tx = shell.transcript_for_session(9);
    CHECK(tx.session_id() == 9);
    tx.begin_ai_turn(1);
    tx.append_streaming_ai(1, "Here:\n![plot](/work/a/plot.png)\n![gone](/work/a/gone.png)\n");
    tx.finish_ai_turn(1);
    std::vector<TranscriptBlock> images;
    for (auto& b : tx.rendered_blocks()) {
        if (b.kind == TranscriptBlockKind::ImagePoster) images.push_back(std::move(b));
    }
    CHECK(images.size() == 2);
    CHECK(images[0].image_blob_id == "reply-image:9:/work/a/plot.png");
    CHECK(images[1].image_blob_id == "reply-image:9:/work/a/gone.png");
    // The same path in another session is another blob, and another slot.
    SessionTranscript& other = shell.transcript_for_session(10);
    other.begin_ai_turn(1);
    other.append_streaming_ai(1, "![plot](/work/a/plot.png)\n");
    other.finish_ai_turn(1);
    const auto other_blocks = other.rendered_blocks();
    CHECK(other_blocks.size() == 1 && other_blocks[0].image_blob_id == "reply-image:10:/work/a/plot.png");
    CHECK(other_blocks[0].image_key != images[0].image_key);

    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "img-refuse", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair ch;
    sync_ns::ServerSync srv(*store, ch.server_side());
    std::vector<std::string> asked;
    srv.set_blob_resolver([&](const std::string& id) {
        asked.push_back(id);
        sync_ns::ServerSync::BlobResolution r;
        if (id == images[1].image_blob_id) r.refusal = "outside-project";
        else r.later = true;
        return r;
    });
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(ch.window_side());
    CHECK(win.send_hello().is_ok());
    pump(srv, win);

    ReplyImageCache cache;
    for (const auto& b : images) (void)cache.want(b.image_key, b.image_path, b.image_blob_id, b.image_alt, 1);
    cache.sync_with_window(win);
    pump(srv, win);
    cache.sync_with_window(win);
    CHECK(asked.size() == 2);
    const ReplyImageSlot* refused = cache.find(images[1].image_key);
    CHECK(refused != nullptr && refused->state == ReplyImageState::Refused);
    CHECK(refused->refusal_reason == "outside-project");
    const ReplyImageSlot* waiting = cache.find(images[0].image_key);
    CHECK(waiting != nullptr && waiting->state == ReplyImageState::Fetching);
    // The resolver's later answer: the bytes reach the slot that waited.
    const auto png = make_valid_png(4, 3, 64);
    CHECK(srv.answer_blob(images[0].image_blob_id, store_ns::ByteSpan(png)).is_ok());
    pump(srv, win);
    cache.sync_with_window(win);
    waiting = cache.find(images[0].image_key);
    CHECK(waiting != nullptr && waiting->state == ReplyImageState::Shown && waiting->original_bytes == png);
    CHECK(srv.blobs_awaited() == 0);
    // The slot alone holds it: neither end of the link keeps a copy.
    CHECK(!srv.holds_blob(images[0].image_blob_id) && !win.get_blob(images[0].image_blob_id));
}

// A picture's place is sized by its header: every WebP and JPEG shape has its own extent, and one that gives none is no
// picture (v1.0.80 src/image_check.cpp).
void test_image_header_extents() {
    const auto extent = [](std::vector<std::uint8_t> bytes, std::size_t size) {
        bytes.resize(std::max(size, bytes.size()));
        const auto header = inspect_image_header(bytes);
        return std::pair<std::uint32_t, std::uint32_t>(header.width_px, header.height_px);
    };
    const std::uint32_t lossless = (300u - 1u) | ((200u - 1u) << 14);
    const auto byte = [&](int n) { return static_cast<std::uint8_t>(lossless >> (8 * n)); };
    CHECK(extent({'R', 'I', 'F', 'F', 32, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', 'L', 16, 0, 0, 0, 0x2f, byte(0),
                  byte(1), byte(2), byte(3)}, 40) == std::make_pair(300u, 200u));
    CHECK(extent({'R', 'I', 'F', 'F', 32, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', ' ', 16, 0, 0, 0, 0, 0, 0, 0x9d,
                  0x01, 0x2a, 0x2c, 0x01, 0xc8, 0x00}, 40) == std::make_pair(300u, 200u));
    // A JPEG whose frame is not baseline or progressive (SOF1).
    CHECK(extent({0xff, 0xd8, 0xff, 0xc1, 0x00, 0x11, 0x08, 0x00, 0xc8, 0x01, 0x2c}, 24) == std::make_pair(300u, 200u));
    CHECK(extent({0xff, 0xd8, 0xff, 0xda, 0x00, 0x11}, 24) == std::make_pair(0u, 0u));
    CHECK(extent({'R', 'I', 'F', 'F', 32, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', ' '}, 40) == std::make_pair(0u, 0u));
}

// The window checks what came as the server does, and says why with the server's codes (v1.0.80 checked it twice too).
void test_reply_image_checked_again() {
    ReplyImageCache cache;
    const auto refused = [&](const std::string& key, std::vector<std::uint8_t> bytes) {
        (void)cache.want(key, key, key, "", 1);
        (void)cache.issue_fetches();
        cache.deliver_blob(key, std::move(bytes));
        const auto* slot = cache.find(key);
        CHECK(slot != nullptr && slot->state == ReplyImageState::Refused && slot->original_bytes.empty());
        return slot != nullptr ? slot->refusal_reason : std::string();
    };
    CHECK(refused("wide", make_valid_png(9000, 10)) == "image-too-big 9000x10");
    CHECK(refused("many", make_valid_png(8000, 8000)) == "image-too-big 8000x8000");
    CHECK(refused("long", make_valid_png(4, 4, 11u * 1024u * 1024u)).rfind("too-large ", 0) == 0);
    CHECK(refused("text", {'h', 'e', 'l', 'l', 'o'}) == "not-image");
    CHECK(refused("gif", {'G', 'I', 'F', '8', '9', 'a', 4, 0, 4, 0, 0, 0, 0, 0x55}) == "damaged-header gif");
}

// v1.0.80 let go of what is out of sight once 64 MiB is held, and read the file again when it was drawn again
// (src/reply_images.cpp trim, src/server/reply_image.cpp).
void test_reply_images_out_of_sight_are_let_go_and_read_again() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "let-go", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair ch;
    sync_ns::ServerSync srv(*store, ch.server_side());
    std::vector<std::string> reads;   // what the resolver was asked for and has not answered
    srv.set_blob_resolver([&](const std::string& id) {
        reads.push_back(id);
        sync_ns::ServerSync::BlobResolution r;
        r.later = true;
        return r;
    });
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(ch.window_side());
    CHECK(win.send_hello().is_ok());
    pump(srv, win);

    ReplyImageCache cache;
    const auto id = [](int n) { return sync_ns::reply_image_blob_id(41, "/tmp/" + std::to_string(n) + ".png"); };
    const auto draw = [&](int n, std::uint64_t frame) { return cache.want(id(n), "", id(n), "", frame).state; };
    // Every file is `width` wide now, and just over 9 MiB, so that eight pass the 64 MiB held.
    const auto settle = [&](std::uint32_t width) {
        for (int round = 0; round < 8; ++round) {
            cache.sync_with_window(win);
            CHECK(cache.in_flight_count() <= ReplyImageCache::kMaxInFlight);
            pump(srv, win, 1);
            const auto answer = std::exchange(reads, {});
            const auto file = make_valid_png(width, 3, 9u * 1024u * 1024u);
            for (const auto& asked : answer) {
                CHECK(srv.answer_blob(asked, store_ns::ByteSpan(file)).is_ok());
                CHECK(!srv.holds_blob(asked));
            }
            pump(srv, win);
        }
        cache.sync_with_window(win);
    };
    for (int n = 0; n < 7; ++n) (void)draw(n, 1);
    settle(4);
    CHECK(cache.held_bytes() < ReplyImageCache::kMaxHeldBytes);
    for (int n = 0; n < 7; ++n) CHECK(cache.find(id(n))->state == ReplyImageState::Shown);
    const std::uint64_t first_version = cache.find(id(0))->version;
    // Within the bound an image out of sight stays, and drawn again is not asked for again.
    (void)draw(6, 2);
    settle(5);
    CHECK(cache.find(id(0)) != nullptr && cache.find(id(0))->header.width_px == 4);
    // Past it, the least recently drawn goes; what is in sight stays, however long nothing is drawn.
    CHECK(draw(1, 3) == ReplyImageState::Shown);
    (void)draw(7, 3);
    settle(5);
    CHECK(cache.find(id(0)) == nullptr);
    CHECK(cache.find(id(1)) != nullptr && cache.find(id(7)) != nullptr && cache.find(id(7))->header.width_px == 5);
    CHECK(cache.held_bytes() <= ReplyImageCache::kMaxHeldBytes);
    CHECK(!win.get_blob(id(7)) && !srv.holds_blob(id(7)));
    // Drawn again it is read again: the file rewritten since shows its new picture.
    CHECK(draw(0, 4) == ReplyImageState::Wanted);
    settle(6);
    CHECK(cache.find(id(0))->state == ReplyImageState::Shown && cache.find(id(0))->header.width_px == 6);
    CHECK(cache.find(id(0))->version != first_version);
    CHECK(cache.held_bytes() <= ReplyImageCache::kMaxHeldBytes);

    // A link lost under an ask is an ask that did not reach the server: asked again, up to three times, then said.
    (void)draw(8, 5);
    cache.sync_with_window(win);
    for (unsigned lost = 1; lost < ReplyImageCache::kMaxTries; ++lost) {
        CHECK(cache.find(id(8))->state == ReplyImageState::Fetching);
        win.on_link_reconnected();
        cache.sync_with_window(win);
        CHECK(cache.find(id(8))->tries == lost && cache.find(id(8))->state == ReplyImageState::Fetching);
    }
    win.on_link_reconnected();
    cache.sync_with_window(win);
    CHECK(cache.find(id(8))->state == ReplyImageState::Refused && cache.find(id(8))->refusal_reason == "unreachable 3");
}

// The link ends with two images asked for and a third wanted while there is none: all three come on the next link, and no
// slot is left waiting for an answer that was lost.
void test_images_are_asked_for_again_on_a_new_link() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "img-again", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair ch;
    const auto later = [](const std::string&) {
        sync_ns::ServerSync::BlobResolution r;
        r.later = true;
        return r;
    };
    auto srv = std::make_unique<sync_ns::ServerSync>(*store, ch.server_side());
    srv->set_blob_resolver(later);
    CHECK(srv->start().is_ok());
    struct Port final : sync_ns::ChannelTransport {
        sync_ns::ChannelTransport& inner;
        bool down = false;
        explicit Port(sync_ns::ChannelTransport& t) : inner(t) {}
        sync_ns::Status send(const std::string& channel, const void* data, std::size_t size) override {
            return down ? sync_ns::Status::make(sync_ns::Code::Busy, "the link is down") : inner.send(channel, data, size);
        }
        sync_ns::Status receive(const std::string& channel, void* data, std::size_t capacity, std::size_t& got) override {
            return inner.receive(channel, data, capacity, got);
        }
    } port(ch.window_side());
    sync_ns::WindowSync win(port);
    CHECK(win.send_hello().is_ok());
    pump(*srv, win);

    ReplyImageCache cache;
    const auto want = [&](const std::string& name) { (void)cache.want(name, "/w/" + name, "reply-image:9:/w/" + name, name, 1); };
    const auto state = [&](const std::string& name) { return cache.find(name)->state; };
    want("a.png");
    want("b.png");
    cache.sync_with_window(win);
    pump(*srv, win);
    CHECK(state("a.png") == ReplyImageState::Fetching && state("b.png") == ReplyImageState::Fetching);

    srv->stop();
    srv.reset();
    for (const char* name : {sync_ns::kChannelState, sync_ns::kChannelCmd, sync_ns::kChannelBlob}) ch.drop_channel_queues(name);
    port.down = true;
    want("c.png");
    cache.sync_with_window(win);
    CHECK(state("c.png") == ReplyImageState::Wanted);

    port.down = false;
    srv = std::make_unique<sync_ns::ServerSync>(*store, ch.server_side());
    srv->set_blob_resolver(later);
    CHECK(srv->start().is_ok());
    win.on_link_reconnected();
    const auto png = make_valid_png(4, 3, 64);
    for (int frame = 3; frame < 12; ++frame) {
        want("a.png");
        want("b.png");
        want("c.png");
        cache.sync_with_window(win);
        pump(*srv, win);
        for (const char* name : {"a.png", "b.png", "c.png"}) {
            if (state(name) == ReplyImageState::Fetching) {
                CHECK(srv->put_blob(std::string("reply-image:9:/w/") + name, store_ns::ByteSpan(png)).is_ok());
            }
        }
        pump(*srv, win);
    }
    for (const char* name : {"a.png", "b.png", "c.png"}) CHECK(state(name) == ReplyImageState::Shown);
}

void test_issue_1098_image_quote_rich_copy_and_math() {
    const std::string md =
        "# Findings\n"
        "Cost check $5 vs $10 and bound $x \\le 12\\text{k} \\to \\infty$.\n"
        "![Architecture Diagram](/tmp/arch_diagram.png)\n"
        "After the picture paragraph.\n";
    auto blocks = parse_transcript_markdown(77, md, false, false, 41);
    CHECK(blocks.size() == 4);
    CHECK(blocks[0].kind == TranscriptBlockKind::Heading && blocks[0].rendered_text == "Findings");
    CHECK(blocks[1].rendered_text.find("≤") != std::string::npos);
    CHECK(blocks[1].rendered_text.find("→ ∞") != std::string::npos);
    CHECK(blocks[1].rendered_text.find("$5") != std::string::npos);  // currency left intact!
    CHECK(blocks[2].kind == TranscriptBlockKind::ImagePoster);
    // The blob id names the session the reply is from, so the server knows whose project to read it from.
    CHECK(blocks[2].image_blob_id == "reply-image:41:/tmp/arch_diagram.png");
    // Without a session, an image names no blob (the server could not tell whose it is).
    CHECK(parse_transcript_markdown(77, md, false, false)[2].image_blob_id.empty());

    // Deliver original high-res PNG bytes over A10 WindowSync blob channel!
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "img", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair ch;
    sync_ns::ServerSync srv(*store, ch.server_side());
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(ch.window_side());

    const auto orig_png = make_valid_png(1920, 1080, 128);
    CHECK(srv.put_blob(sync_ns::reply_image_blob_id(41, "/tmp/arch_diagram.png"), store_ns::ByteSpan(orig_png)).is_ok());
    CHECK(win.send_hello().is_ok());
    pump(srv, win);

    ReplyImageCache cache;
    (void)cache.want(blocks[2].image_key, blocks[2].image_path, blocks[2].image_blob_id, blocks[2].image_alt, 1);
    cache.sync_with_window(win);
    pump(srv, win);
    cache.sync_with_window(win);
    const ReplyImageSlot* slot = cache.find(blocks[2].image_key);
    CHECK(slot != nullptr && slot->state == ReplyImageState::Shown);
    CHECK(slot->header.format == ImageFormat::Png);
    CHECK(slot->header.width_px == 1920 && slot->header.height_px == 1080);
    CHECK(slot->original_bytes == orig_png);

    blocks[2].image_header = slot->header;
    blocks[2].image_original_bytes = slot->original_bytes;

    // 1. Double-click to quote image (#1098): preserves existing draft text & caret AND never touches clipboard!
    DraftState draft;
    draft.text = "Please inspect this: ";
    draft.caret = draft.text.size();
    ClipboardBundle clipboard_before;
    clipboard_before.has_content = true;
    clipboard_before.plain_text = "prior clipboard content";
    CHECK(quote_image_into_draft(draft, blocks[2]).is_ok());
    CHECK(draft.text == "Please inspect this: ");
    CHECK(draft.caret == draft.text.size());
    CHECK(draft.quoted_images.size() == 1);
    CHECK(draft.quoted_images[0].original_bytes == orig_png);
    CHECK(clipboard_before.plain_text == "prior clipboard content");

    // 2. Right-click Copy Image (#1098): full original resolution payload across HTML/RTF/raw image!
    const ClipboardBundle img_cb = copy_image_at_original_resolution(blocks[2]);
    CHECK(img_cb.has_content);
    CHECK(img_cb.images.size() == 1);
    CHECK(img_cb.images[0].width_px == 1920 && img_cb.images[0].height_px == 1080);
    CHECK(img_cb.images[0].original_bytes == orig_png);
    CHECK(img_cb.html.find("data:image/png;base64,") != std::string::npos);
    CHECK(img_cb.rtf.find("\\pngblip") != std::string::npos);

    // 3. Select paragraph above -> image -> paragraph below & copy once (#1098):
    TranscriptSelection sel{true, 1, 0, 3, blocks[3].rendered_text.size()};
    const ClipboardBundle mixed = copy_mixed_selection(sel, blocks);
    CHECK(mixed.has_content);
    CHECK(mixed.images.size() == 1 && mixed.images[0].original_bytes == orig_png);
    CHECK(mixed.plain_text.find("Cost check") != std::string::npos);
    CHECK(mixed.plain_text.find("Architecture Diagram (/tmp/arch_diagram.png)") != std::string::npos);
    CHECK(mixed.plain_text.find("After the picture paragraph.") != std::string::npos);
    const auto p_top = mixed.html.find("Cost check");
    const auto p_img = mixed.html.find("<img ");
    const auto p_bot = mixed.html.find("After the picture paragraph.");
    CHECK(p_top < p_img && p_img < p_bot);

    // Stella finding #3: RTF copy with accented UTF-8 (é, ü, π) and astral emoji (🚀) around an image emits pure ASCII RTF with \uc1\uN? + UTF-16 surrogates!
    const auto u_blocks = parse_transcript_markdown(
        2,
        "Caf\xC3\xA9 \xC3\xBC \xCF\x80\n\n![Arch](/tmp/arch_diagram.png)\n\nLaunch \xF0\x9F\x9A\x80 ok",
        false, false);
    CHECK(u_blocks.size() == 3);
    auto u_img = u_blocks[1];
    u_img.image_original_bytes = orig_png;
    u_img.image_header = ImageHeader{ImageFormat::Png, 1920, 1080};
    std::vector<TranscriptBlock> u_sel_blocks = {u_blocks[0], u_img, u_blocks[2]};
    const ClipboardBundle u_cb = copy_mixed_selection(TranscriptSelection{true, 0, 0, 2, u_blocks[2].rendered_text.size()}, u_sel_blocks);
    CHECK(u_cb.has_content);
    CHECK(u_cb.rtf.find("\\uc1") != std::string::npos);
    CHECK(u_cb.rtf.find("\\u233?") != std::string::npos);     // é (U+00E9)
    CHECK(u_cb.rtf.find("\\u252?") != std::string::npos);     // ü (U+00FC)
    CHECK(u_cb.rtf.find("\\u960?") != std::string::npos);     // π (U+03C0)
    CHECK(u_cb.rtf.find("\\u-10179?\\u-8576?") != std::string::npos);  // 🚀 (U+1F680 UTF-16 surrogates 0xD83D, 0xDE80)
    for (char raw_ch : u_cb.rtf) {
        CHECK(static_cast<unsigned char>(raw_ch) < 0x80u);
    }

    // Partial endpoint selection around an image in both directions (anchor < focus and anchor > focus):
    // Markdown paste must emit text_piece for partially selected endpoints and never leak unselected text.
    auto p_blocks = parse_transcript_markdown(
        3,
        "Unselected lead-in. Selected suffix\n\n![Arch](/tmp/arch_diagram.png)\n\nSelected prefix and unselected tail.",
        false, false);
    CHECK(p_blocks.size() == 3);
    p_blocks[1].image_original_bytes = orig_png;
    p_blocks[1].image_header = ImageHeader{ImageFormat::Png, 1920, 1080};
    const std::size_t suffix_off = p_blocks[0].rendered_text.find("Selected suffix");
    CHECK(suffix_off != std::string::npos && suffix_off > 0);
    const std::size_t prefix_len = std::string("Selected prefix").size();
    CHECK(prefix_len < p_blocks[2].rendered_text.size());

    const ClipboardBundle p_fwd = copy_mixed_selection(
        TranscriptSelection{true, 0, suffix_off, 2, prefix_len}, p_blocks);
    const ClipboardBundle p_rev = copy_mixed_selection(
        TranscriptSelection{true, 2, prefix_len, 0, suffix_off}, p_blocks);
    for (const ClipboardBundle* bundle : {&p_fwd, &p_rev}) {
        CHECK(bundle->has_content);
        CHECK(bundle->images.size() == 1 && bundle->images[0].original_bytes == orig_png);
        CHECK(bundle->plain_text == "Selected suffix\n\nArch (/tmp/arch_diagram.png)\nSelected prefix");
        CHECK(bundle->markdown == "Selected suffix\n\n![Arch](/tmp/arch_diagram.png)\n\nSelected prefix");
        CHECK(bundle->plain_text.find("Unselected") == std::string::npos);
        CHECK(bundle->plain_text.find("unselected") == std::string::npos);
        CHECK(bundle->markdown.find("Unselected") == std::string::npos);
        CHECK(bundle->markdown.find("unselected") == std::string::npos);
        CHECK(bundle->html.find("Unselected") == std::string::npos);
        CHECK(bundle->html.find("unselected") == std::string::npos);
        CHECK(bundle->rtf.find("Unselected") == std::string::npos);
        CHECK(bundle->rtf.find("unselected") == std::string::npos);
        const auto h_suf = bundle->html.find("<p>Selected suffix</p>");
        const auto h_img = bundle->html.find("<img src=\"data:image/png;base64,");
        const auto h_pre = bundle->html.find("<p>Selected prefix</p>");
        CHECK(h_suf != std::string::npos && h_img != std::string::npos && h_pre != std::string::npos);
        CHECK(h_suf < h_img && h_img < h_pre);
        const auto r_suf = bundle->rtf.find("Selected suffix\\par ");
        const auto r_img = bundle->rtf.find("{\\pict\\pngblip");
        const auto r_pre = bundle->rtf.find("Selected prefix\\par ");
        CHECK(r_suf != std::string::npos && r_img != std::string::npos && r_pre != std::string::npos);
        CHECK(r_suf < r_img && r_img < r_pre);
    }
    CHECK(p_fwd.plain_text == p_rev.plain_text);
    CHECK(p_fwd.markdown == p_rev.markdown);
    CHECK(p_fwd.html == p_rev.html);
    CHECK(p_fwd.rtf == p_rev.rtf);

    // Fully selected interior text block still preserves raw_markdown while partial endpoints emit text_piece:
    auto m_blocks = parse_transcript_markdown(
        4,
        "Drop lead. Keep tail\n"
        "## Interior $x \\le 5$\n"
        "![Arch](/tmp/arch_diagram.png)\n"
        "Keep head and drop tail.",
        false, false);
    CHECK(m_blocks.size() == 4);
    m_blocks[2].image_original_bytes = orig_png;
    m_blocks[2].image_header = ImageHeader{ImageFormat::Png, 1920, 1080};
    const std::size_t m_suf = m_blocks[0].rendered_text.find("Keep tail");
    const std::size_t m_pre = std::string("Keep head").size();
    CHECK(m_suf != std::string::npos && m_suf > 0);
    const ClipboardBundle m_fwd = copy_mixed_selection(
        TranscriptSelection{true, 0, m_suf, 3, m_pre}, m_blocks);
    const ClipboardBundle m_rev = copy_mixed_selection(
        TranscriptSelection{true, 3, m_pre, 0, m_suf}, m_blocks);
    CHECK(m_fwd.markdown == "Keep tail\n\n## Interior $x \\le 5$\n\n![Arch](/tmp/arch_diagram.png)\n\nKeep head");
    CHECK(m_rev.markdown == m_fwd.markdown);
    CHECK(m_fwd.plain_text == m_rev.plain_text);
    CHECK(m_fwd.html == m_rev.html);
    CHECK(m_fwd.rtf == m_rev.rtf);
    CHECK(m_fwd.markdown.find("Drop lead") == std::string::npos);
    CHECK(m_fwd.markdown.find("drop tail") == std::string::npos);

    // Single-block full vs partial selection in both directions:
    const ClipboardBundle s_full_fwd = copy_mixed_selection(
        TranscriptSelection{true, 1, 0, 1, m_blocks[1].rendered_text.size()}, m_blocks);
    const ClipboardBundle s_full_rev = copy_mixed_selection(
        TranscriptSelection{true, 1, m_blocks[1].rendered_text.size(), 1, 0}, m_blocks);
    CHECK(s_full_fwd.markdown == "## Interior $x \\le 5$");
    CHECK(s_full_rev.markdown == s_full_fwd.markdown);
    const ClipboardBundle s_part_rev = copy_mixed_selection(
        TranscriptSelection{true, 0, m_blocks[0].rendered_text.size(), 0, m_suf}, m_blocks);
    CHECK(s_part_rev.markdown == "Keep tail");
    CHECK(s_part_rev.plain_text == "Keep tail");
}

void test_r239_knight_rider_cursor_and_a10_sync() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "cur", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::SessionCursorEngine engine(*store);
    CHECK(engine.open().is_ok());
    CHECK(engine.register_session("emma", 42, true).is_ok());

    sync_ns::SessionActivityInputs in;
    in.session_id = 42;
    in.ai = "emma";
    in.goal = "/goal polish a11";
    CHECK(engine.set_session_state(in).is_ok());

    sync_ns::MemoryChannelPair ch;
    sync_ns::ServerSync srv(*store, ch.server_side());
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(ch.window_side());
    CHECK(win.send_hello().is_ok());
    pump(srv, win);

    WindowShell shell;
    CHECK(shell.open_tab([&]{ TabState t; t.tab_id = 1; t.session_id = 42; t.group = TabGroup::Ai; t.title = "Emma"; return t; }()).is_ok());
    AnimationPolicy anim;
    shell.sync_from_engine(win, sync_ns::LinkPhase::Connected, 100, 0.016, anim);
    KnightRiderBar& bar = shell.cursor_for_session(42);
    CHECK(bar.state().look == sync_ns::CursorLook::Pulse);  // active /goal -> pulsing blue!

    // Suppressed animation holds blue lit and NEVER converts Pulse to Grey!
    AnimationPolicy suppressed;
    suppressed.reduce_motion = true;
    bar.tick(0.050, suppressed);
    CHECK(bar.state().look == sync_ns::CursorLook::Pulse);
    CHECK(!bar.state().animating);
    CHECK(bar.state().lit_level == 1.0f);

    // Active child agents -> multi-lamp bounce sweep!
    in.goal.clear();
    in.open_turn = true;
    in.child_agents = 3;
    CHECK(engine.set_session_state(in).is_ok());
    pump(srv, win);
    shell.sync_from_engine(win, sync_ns::LinkPhase::Connected, 50, 0.050, anim);
    CHECK(bar.state().look == sync_ns::CursorLook::Pulse);
    CHECK(bar.state().lamp_count == 4);
    CHECK(shell.tab_strip().find_tab(1)->working_agents == 4);

    // Clear all pending waits -> Grey ONLY when stopped and waiting on nothing!
    in.open_turn = false;
    in.child_agents = 0;
    CHECK(engine.set_session_state(in).is_ok());
    pump(srv, win);
    shell.sync_from_engine(win, sync_ns::LinkPhase::Connected, 50, 0.050, anim);
    CHECK(bar.state().look == sync_ns::CursorLook::Grey);
    CHECK(!bar.on_nudge(false));
    CHECK(bar.state().nudge_flash == 1.0f);
    CHECK(bar.on_nudge(true));
}

void test_terminal_kinetic_scroll_and_sound_events() {
    TerminalTabView term(99, 40, 6);
    term.feed_output("\x1b]2;build-shell\x07line0\nline1\n\x1b[32mgreen line\x1b[0m\nline3\nline4\nline5\nline6\nline7\n");
    CHECK(term.title() == "build-shell");
    CHECK(term.total_lines() >= 8);
    const auto matches = term.find_matches("green");
    CHECK(matches.size() == 1);
    term.set_selection(matches[0].line, 0, matches[0].line, 10);
    CHECK(term.copy_selection() == "green line");

    term.scroll().fling(1200.0f);
    for (int i = 0; i < 60; ++i) term.scroll().tick(0.016, false);
    CHECK(term.scroll().offset() <= term.scroll().max_offset());

    SoundEvents sounds;
    std::vector<std::string> heard;
    sounds.set_sink([&](const char* event) { heard.emplace_back(event); });
    // A locked window raises no sound, nor one that puts back a selection it kept.
    CHECK(!sounds.raise(sound_event::kPromptSent, false));
    sounds.set_held(true);
    CHECK(!sounds.raise(sound_event::kTabSelected, true));
    sounds.set_held(false);
    CHECK(heard.empty());
    CHECK(sounds.raise(sound_event::kPromptSent, true));
    CHECK(heard == std::vector<std::string>{"prompt_sent"});
}

void test_client_lock_platforms_blanking_and_starlark_refusal() {
    CHECK(map_apple_la_error(kAppleLAErrorUserCancel) == LockAnswer::Cancelled);
    CHECK(map_apple_la_error(kAppleLAErrorPasscodeNotSet) == LockAnswer::Unavailable);
    CHECK(map_apple_la_error(kAppleLAErrorAuthenticationFailed) == LockAnswer::Failed);
    CHECK(map_windows_consent_result(kWinConsentVerified) == LockAnswer::Granted);
    CHECK(map_windows_consent_result(kWinConsentCanceled) == LockAnswer::Cancelled);
    CHECK(map_windows_consent_result(kWinConsentDeviceNotPresent) == LockAnswer::Unavailable);
    CHECK(map_linux_pam_polkit(kPamPolkitSuccess) == LockAnswer::Granted);
    CHECK(map_linux_pam_polkit(kPamPolkitCancelled) == LockAnswer::Cancelled);
    CHECK(map_linux_pam_polkit(kPamPolkitUnavailable) == LockAnswer::Unavailable);

    WindowShell shell(ChromeConfig{}, PlatformAuthKind::LinuxPamPolkit, 10.0, true);
    bool grant_next = false;
    shell.set_authenticator(make_platform_authenticator(
        PlatformAuthKind::AppleLocalAuthentication,
        [&](std::uint64_t attempt, LockAuthenticator::Callback cb) {
            cb(attempt, grant_next ? LockAnswer::Granted : LockAnswer::Failed, grant_next ? "" : "bad touch");
        }));

    WidgetTree tree;
    WidgetNode n;
    n.kind = WidgetKind::Text;
    n.text = "Sensitive conversation data";
    tree.add_node(std::move(n));
    shell.set_panel_tree(0, std::move(tree));

    // Starts locked: surface & transcript immediately blanked!
    const RenderedFrame f_locked = shell.render_active_frame(0);
    CHECK(f_locked.locked && f_locked.content_blanked);
    CHECK(f_locked.cmd_count == 1 && f_locked.cmds[0].kind == DrawCmdKind::LockScreenOverlay);
    CHECK(!shell.record_user_input(1.0));

    // Game/Starlark layer attempt to disable or spoof lock is strictly refused & audited!
    const Status spoof = shell.game_attempt_lock_override("disable_lock");
    CHECK(spoof.code() == store_ns::Status::Code::Refused);
    CHECK(!shell.client_lock().draws_content());
    CHECK(!shell.client_lock().audit_log().empty());

    // Stale attempt answer ignored; fresh granted answer unlocks; idle timer relocks after 10s!
    (void)shell.request_unlock(2.0);
    CHECK(!shell.client_lock().draws_content());
    CHECK(!shell.client_lock().answer(999, LockAnswer::Granted, 2.5));
    CHECK(!shell.client_lock().draws_content());

    grant_next = true;
    (void)shell.request_unlock(3.0);
    CHECK(shell.client_lock().draws_content());
    const RenderedFrame f_unlocked = shell.render_active_frame(0);
    CHECK(!f_unlocked.locked && !f_unlocked.content_blanked && f_unlocked.cmd_count >= 2);

    shell.tick_lock(13.0);  // 3.0 + 10.0s idle -> auto relocks!
    CHECK(!shell.client_lock().draws_content());
    CHECK(shell.client_lock().reason() == LockReason::Idle);
    CHECK(shell.render_active_frame(0).content_blanked);
}

void test_all_32_widgets_virtual_scroll_modal_and_diagnostic_banner() {
    WidgetTree tree;
    WidgetNode root;
    root.kind = WidgetKind::Column;
    const std::uint32_t root_id = tree.add_node(std::move(root));

    // Exercise ALL 32 WidgetKind enum values in one tree:
    const WidgetKind all_kinds[] = {
        WidgetKind::Column,      WidgetKind::Row,        WidgetKind::Stack,       WidgetKind::Split,
        WidgetKind::Grid,        WidgetKind::Scroll,     WidgetKind::Card,        WidgetKind::Section,
        WidgetKind::Collapsible, WidgetKind::Tabs,       WidgetKind::Modal,       WidgetKind::Toolbar,
        WidgetKind::Text,        WidgetKind::Badge,      WidgetKind::Markdown,    WidgetKind::CodeDiff,
        WidgetKind::KvList,      WidgetKind::DataTable,  WidgetKind::EmptyState,  WidgetKind::CursorPip,
        WidgetKind::KnightRider, WidgetKind::Meter,      WidgetKind::Sparkline,   WidgetKind::LogStream,
        WidgetKind::TerminalSlot,WidgetKind::Composer,   WidgetKind::Button,      WidgetKind::Toggle,
        WidgetKind::Segmented,   WidgetKind::Select,     WidgetKind::TextInput,   WidgetKind::SearchInput,
    };
    std::uint32_t scroll_id = kInvalidNode;
    std::uint32_t modal_id = kInvalidNode;
    std::uint32_t btn_id = kInvalidNode;
    std::uint32_t panel_id = kInvalidNode;
    for (WidgetKind k : all_kinds) {
        WidgetNode wn;
        wn.kind = k;
        wn.label = widget_kind_name(k);
        wn.text = wn.label;
        wn.action_id = std::string("act_") + wn.label;
        wn.checked = true;
        wn.focusable = (k == WidgetKind::Button || k == WidgetKind::Toggle || k == WidgetKind::Composer);
        wn.interactive = wn.focusable;
        wn.meter_value = 0.7f;
        wn.series = {0.2f, 0.8f, 0.5f};
        if (k == WidgetKind::Scroll) {
            wn.row_height = 20.0f;
            wn.total_rows = 50000;  // 50k virtualized rows!
            wn.scroll_y = 1000.0f;
            wn.style.fixed_h = 200.0f;
        } else if (k == WidgetKind::Modal) {
            wn.modal_open = true;
        }
        const std::uint32_t nid = tree.add_node(std::move(wn), root_id);
        if (k == WidgetKind::Scroll) scroll_id = nid;
        if (k == WidgetKind::Modal) modal_id = nid;
        if (k == WidgetKind::Button) btn_id = nid;
        if (k == WidgetKind::Card) panel_id = nid;
    }

    WindowShell shell(ChromeConfig{}, PlatformAuthKind::LinuxPamPolkit, 600.0, false);
    shell.set_panel_tree(panel_id, std::move(tree));
    shell.set_panel_starlark_error(panel_id, "sprint_panel", "Eval error — last-good view kept", "runtime.star:42 division by zero");
    shell.renderer().set_active_modal_id(modal_id);

    const RenderedFrame rf = shell.render_active_frame(1);
    CHECK(!rf.locked && !rf.arena_overflow);
    // Virtualized 50,000-row scroll emitted ONLY visible window (~12 rows), never 50,000 commands!
    CHECK(rf.boxes[scroll_id].first_virtual_row == 50);
    CHECK(rf.boxes[scroll_id].last_virtual_row < 70);
    CHECK(rf.cmd_count < 200);

    // Click DiagnosticBanner "Send error to AI" hit box:
    const HitEntry* diag_hit = nullptr;
    for (std::size_t i = 0; i < rf.hit_count; ++i) {
        if (rf.hits[i].role == HitRole::DiagnosticSendToAi) {
            diag_hit = &rf.hits[i];
            break;
        }
    }
    CHECK(diag_hit != nullptr);
    const UiAction act = shell.click(diag_hit->rect.x + 4.0f, diag_hit->rect.y + 4.0f, 1.0);
    CHECK(act.kind == UiActionKind::SendDiagnosticToAi);
    CHECK(shell.forwarded_ai_diagnostics().size() == 1);
    CHECK(shell.forwarded_ai_diagnostics()[0].find("sprint_panel") != std::string::npos);

    // Escape dismisses modal cleanly:
    const UiAction esc = shell.key_press(KeyEvent{KeyCode::Escape, false, false, false, false, true}, 2.0);
    CHECK(esc.kind == UiActionKind::DismissModal);
    CHECK(shell.renderer().active_modal_id() == kInvalidNode);
    (void)btn_id;
}

void test_window_handover_roundtrip_and_crc_corruption() {
    WindowShell a(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(a.open_tab([&]{ TabState t; t.tab_id = 1; t.session_id = 10; t.group = TabGroup::Dashboard; t.title = "Sprint"; return t; }()).is_ok());
    CHECK(a.open_tab([&]{ TabState t; t.tab_id = 2; t.session_id = 20; t.group = TabGroup::Ai; t.title = "Emma"; return t; }()).is_ok());
    CHECK(a.open_tab([&]{ TabState t; t.tab_id = 3; t.session_id = 21; t.group = TabGroup::Ai; t.title = "TempTab"; return t; }()).is_ok());
    CHECK(a.select_tab(2, 1.0).is_ok());
    CHECK(a.tab_strip().set_tab_draft(2, "saved handover draft", 312.5f, 3, 9).is_ok());
    CHECK(a.close_tab(3, 2.0).is_ok());  // push to undo-close stack!

    DraftState& d = a.draft_for_session(20);
    d.text = "unsent prompt with image";
    d.caret = 6;
    d.quoted_images.push_back(QuotedImageRef{"/tmp/x.png", "blob-1", "img", {1, 2, 3}, ImageHeader{ImageFormat::Png, 64, 64}});
    a.selection_for_session(20) = TranscriptSelection{true, 1, 2, 4, 8};

    a.text_steps() = -3;
    a.draft_for_session(20).held_text = "held, not sent";
    a.tab_places() = {{"ai:Emma", "boards"}, {"tab:7", ""}};
    const auto blob = a.save_handover();

    // Corrupt byte must fail CRC32C without touching target state!
    auto corrupt = blob;
    corrupt[blob.size() / 2] ^= 0x10;
    WindowShell b(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(!b.restore_handover(store_ns::ByteSpan(corrupt)).is_ok());
    CHECK(b.tab_strip().tabs().empty());
    b.text_steps() = 1;   // what it read from the disk, before the other's last choice was there

    // Valid handover preserves tabs, active tab, draft, quoted images, selection, scroll, and undo stack!
    CHECK(b.restore_handover(store_ns::ByteSpan(blob)).is_ok());
    CHECK(b.tab_strip().tabs().size() == 2);
    CHECK(b.tab_strip().active_tab_id() == 2);
    CHECK(std::abs(b.tab_strip().find_tab(2)->scroll_y - 312.5f) < 0.02f);
    CHECK(b.text_steps() == -3 && b.tab_places() == a.tab_places());
    CHECK(b.draft_for_session(20).held_text == "held, not sent");
    CHECK(b.draft_for_session(20).text == "unsent prompt with image");
    CHECK(b.draft_for_session(20).quoted_images.size() == 1);
    CHECK(b.selection_for_session(20).active && b.selection_for_session(20).end_block == 4);
    std::uint64_t undone = 0;
    CHECK(b.undo_close_tab(3.0, &undone).is_ok());
    CHECK(undone == 3);
}

void test_r240_r241_secrets_dialog() {
    // Test on Phone form factor too so focus restoration CANNOT rely on focus_prompt_each_frame alone!
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Phone, 390.0f, 844.0f, {}, true);
    CHECK(shell.open_tab([&] {
        TabState t;
        t.tab_id = 1;
        t.session_id = 10;
        t.group = TabGroup::Ai;
        t.title = "Emma";
        return t;
    }()).is_ok());

    WidgetTree ui;
    WidgetNode root;
    root.kind = WidgetKind::Column;
    const std::uint32_t root_id = ui.add_node(std::move(root));

    WidgetNode other_btn;
    other_btn.kind = WidgetKind::Button;
    other_btn.label = "Send";
    other_btn.focusable = true;
    other_btn.interactive = true;
    other_btn.style.fixed_h = 36.0f;
    (void)ui.add_node(std::move(other_btn), root_id);

    WidgetNode composer;
    composer.kind = WidgetKind::Composer;
    composer.action_id = "chat_composer";
    composer.label = "Ask Emma...";
    composer.focusable = true;
    composer.interactive = true;
    composer.style.fixed_h = 56.0f;
    const std::uint32_t composer_id = ui.add_node(std::move(composer), root_id);

    shell.set_panel_tree(0, std::move(ui));
    shell.renderer().set_prompt_widget_id(composer_id);
    shell.renderer().set_focused_widget_id(composer_id);
    CHECK(shell.render_active_frame().focused_widget_id == composer_id);

    // R240: Open secret dialog, paste value -> stays open with centered masked text;
    // fail on first Enter -> stays open with error; succeed on retry Enter -> closes immediately
    // with zero confirmation dialog and restores keyboard focus directly to Composer!
    CHECK(shell.open_secret_prompt(1, "emma", "default", "OPENAI_API_KEY").is_ok());
    CHECK(shell.secret_dialog().is_open());
    CHECK(!shell.secret_dialog().card().show_confirmation_message);
    CHECK(shell.secret_dialog().card().pill.text_align == TextAlign::Center);

    const std::string raw_secret_a = "sk-top-secret-r240-9876";
    CHECK(shell.paste_into_secret_dialog(raw_secret_a + "\n").is_ok());
    // Paste MUST populate masked field and MUST NOT auto-close before Enter!
    CHECK(shell.secret_dialog().is_open());

    const RenderedFrame rf_pasted = shell.render_active_frame(1);
    bool found_centered_pill_mask = false;
    for (std::size_t i = 0; i < rf_pasted.cmd_count; ++i) {
        const DrawCmd& cmd = rf_pasted.cmds[i];
        CHECK(cmd.text.find("sk-top-secret") == std::string_view::npos);
        if (cmd.kind == DrawCmdKind::TextRun && cmd.text == std::string(raw_secret_a.size(), '*')) {
            CHECK(cmd.text_align == TextAlign::Center);
            found_centered_pill_mask = true;
        }
    }
    CHECK(found_centered_pill_mask);

    int save_calls = 0;
    bool fail_next_save = true;
    std::string saved_scope;
    std::string saved_key;
    std::string saved_val;
    shell.set_secret_save_handler([&](const std::string& scope, const std::string& key, const std::string& val) {
        ++save_calls;
        saved_scope = scope;
        saved_key = key;
        saved_val = val;
        if (fail_next_save) {
            return nexus::app::store::Status::failed("vault write refused: retry " + val);
        }
        return nexus::app::store::Status::ok();
    });

    KeyEvent enter_ev;
    enter_ev.key = KeyCode::Enter;
    const UiAction fail_act = shell.key_press(enter_ev, 2.0);
    CHECK(fail_act.action_id == "ask_pill_retry");
    CHECK(save_calls == 1);
    CHECK(saved_scope == "vault/emma/default");
    CHECK(saved_key == "OPENAI_API_KEY");
    CHECK(saved_val == raw_secret_a);
    // Must stay open on failure AND emit fixed safe structured message (zero backend error echo!).
    CHECK(shell.secret_dialog().is_open());
    CHECK(!shell.secret_dialog().card().show_confirmation_message);
    CHECK(shell.secret_dialog().card().error_message == "Could not save secret. Press Enter to retry.");
    CHECK(shell.secret_dialog().card().error_message.find("vault write refused") == std::string::npos);
    CHECK(shell.secret_dialog().card().error_message.find(raw_secret_a) == std::string::npos);

    const RenderedFrame rf_err = shell.render_active_frame(2);
    bool saw_err_banner = false;
    for (std::size_t i = 0; i < rf_err.cmd_count; ++i) {
        CHECK(rf_err.cmds[i].text.find("sk-top-secret") == std::string_view::npos);
        CHECK(rf_err.cmds[i].text.find("vault write refused") == std::string::npos);
        if (rf_err.cmds[i].kind == DrawCmdKind::TextRun &&
            rf_err.cmds[i].text == "Could not save secret. Press Enter to retry.") {
            saw_err_banner = true;
        }
    }
    CHECK(saw_err_banner);

    // Retry Enter succeeds -> closes immediately with NO confirmation popup + focuses Composer directly!
    fail_next_save = false;
    const UiAction ok_act = shell.key_press(enter_ev, 3.0);
    CHECK(ok_act.action_id == "ask_pill_stored");
    CHECK(save_calls == 2);
    CHECK(!shell.secret_dialog().is_open());
    CHECK(!shell.secret_dialog().card().show_confirmation_message);
    CHECK(shell.secret_dialog().card().pill.secret_bytes.empty());
    CHECK(shell.renderer().active_modal_id() == kInvalidNode);
    CHECK(shell.renderer().focused_widget_id() == composer_id);

    const RenderedFrame rf_after = shell.render_active_frame(3);
    CHECK(rf_after.focused_widget_id == composer_id);
    for (std::size_t i = 0; i < rf_after.cmd_count; ++i) {
        CHECK(rf_after.cmds[i].text.find("Stored") == std::string_view::npos);
        CHECK(rf_after.cmds[i].text.find("sk-top-secret") == std::string_view::npos);
    }

    // R241: AI-initiated vault entry prefilled with MINIMAX_API_KEY bound to vault/<ai>/<account>
    CHECK(!shell.open_ai_vault_prompt(1, "emma", "glenn", "../BAD", "req-bad").is_ok());
    CHECK(!shell.open_ai_vault_prompt(1, "emma", "glenn", "MINIMAX_API_KEY", "").is_ok());
    CHECK(!shell.open_ai_vault_prompt(999, "emma", "glenn", "MINIMAX_API_KEY", "req-no-tab").is_ok());

    CHECK(shell.open_ai_vault_prompt(1, "emma", "glenn", "MINIMAX_API_KEY", "req-r241-1").is_ok());
    CHECK(shell.secret_dialog().is_open());
    CHECK(shell.secret_dialog().card().ai_initiated);
    CHECK(shell.secret_dialog().card().tab_id == 1);
    CHECK(shell.secret_dialog().card().vault_scope == "vault/emma/glenn");
    CHECK(shell.secret_dialog().card().pill.key_name == "MINIMAX_API_KEY");
    CHECK(shell.secret_dialog().card().pill.text_align == TextAlign::Center);

    const std::string raw_secret_b = "mm-live-secret-54321";
    CHECK(shell.paste_into_secret_dialog(raw_secret_b).is_ok());
    CHECK(shell.secret_dialog().is_open());
    const SecretPromptOutcome st_ok = shell.submit_secret_dialog();
    CHECK(st_ok == SecretPromptOutcome::Stored);
    CHECK(!shell.secret_dialog().is_open());
    CHECK(!shell.secret_dialog().card().show_confirmation_message);
    CHECK(shell.renderer().focused_widget_id() == composer_id);
    CHECK(shell.secret_dialog().last_notice().has_value());
    CHECK(shell.secret_dialog().last_notice()->outcome_token() == "stored");
    CHECK(shell.secret_dialog().last_notice()->vault_scope == "vault/emma/glenn");
    CHECK(shell.secret_dialog().last_notice()->key_name == "MINIMAX_API_KEY");
    CHECK(shell.secret_dialog().last_notice()->request_id == "req-r241-1");
    CHECK(shell.secret_dialog().last_notice()->audit_summary().find(raw_secret_b) == std::string::npos);

    // Cancel path returns only cancelled with zero secret bytes anywhere
    CHECK(shell.open_ai_vault_prompt(1, "emma", "glenn", "ANTHROPIC_API_KEY", "req-r241-2").is_ok());
    CHECK(shell.paste_into_secret_dialog("ant-cancel-999").is_ok());
    KeyEvent esc_ev;
    esc_ev.key = KeyCode::Escape;
    const UiAction cancel_act = shell.key_press(esc_ev, 4.0);
    CHECK(cancel_act.kind == UiActionKind::DismissModal);
    CHECK(!shell.secret_dialog().is_open());
    CHECK(shell.secret_dialog().card().pill.secret_bytes.empty());
    CHECK(shell.renderer().focused_widget_id() == composer_id);
    CHECK(shell.secret_dialog().last_notice()->outcome_token() == "cancelled");
    CHECK(shell.secret_dialog().last_notice()->audit_summary().find("ant-cancel-999") == std::string::npos);
    // Stella finding #2: 1-character secret on failure NEVER leaks raw backend error text!
    fail_next_save = true;
    CHECK(shell.open_ai_vault_prompt(1, "emma", "glenn", "SHORT_KEY", "req-short-1").is_ok());
    CHECK(shell.paste_into_secret_dialog("x").is_ok());
    CHECK(shell.submit_secret_dialog() == SecretPromptOutcome::Pending);
    CHECK(shell.secret_dialog().is_open());
    CHECK(shell.secret_dialog().card().error_message == "Could not save secret. Press Enter to retry.");
    CHECK(shell.secret_dialog().card().error_message.find("vault write refused") == std::string::npos);
    fail_next_save = false;
    CHECK(shell.submit_secret_dialog() == SecretPromptOutcome::Stored);

    // Stella finding #1: Overlapping second secret prompt is cleanly refused as "busy", leaving caller #1 intact,
    // and BOTH overlapping callers receive exactly one terminal outcome!
    const std::size_t before_overlap_notices = shell.secret_dialog().notices().size();
    CHECK(shell.open_ai_vault_prompt(1, "emma", "glenn", "KEY_ONE", "req-overlap-1").is_ok());
    CHECK(shell.paste_into_secret_dialog("overlap-secret-first").is_ok());
    const nexus::app::store::Status busy_st =
        shell.open_ai_vault_prompt(1, "emma", "glenn", "KEY_TWO", "req-overlap-2");
    CHECK(!busy_st.is_ok());
    CHECK(busy_st.code() == nexus::app::store::Status::Code::Refused);
    CHECK(shell.secret_dialog().is_open());
    CHECK(shell.secret_dialog().card().request_id == "req-overlap-1");
    CHECK(shell.secret_dialog().card().pill.secret_bytes == "overlap-secret-first");
    CHECK(shell.submit_secret_dialog() == SecretPromptOutcome::Stored);
    CHECK(!shell.secret_dialog().is_open());

    const auto& all_notices = shell.secret_dialog().notices();
    CHECK(all_notices.size() == before_overlap_notices + 2);
    CHECK(all_notices[before_overlap_notices].request_id == "req-overlap-2");
    CHECK(all_notices[before_overlap_notices].outcome_token() == "refused");
    CHECK(all_notices[before_overlap_notices].error == "busy");
    CHECK(all_notices[before_overlap_notices + 1].request_id == "req-overlap-1");
    CHECK(all_notices[before_overlap_notices + 1].outcome_token() == "stored");

    for (const auto& d : shell.forwarded_ai_diagnostics()) {
        CHECK(d.find(raw_secret_a) == std::string::npos);
        CHECK(d.find(raw_secret_b) == std::string::npos);
        CHECK(d.find("ant-cancel-999") == std::string::npos);
        CHECK(d.find("overlap-secret-first") == std::string::npos);
    }
}

void test_r242_ai_opened_named_session() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Phone, 390.0f, 844.0f, {}, true);

    CHECK(shell.open_tab([&] {
        TabState t;
        t.tab_id = 1;
        t.session_id = 10;
        t.group = TabGroup::Dashboard;
        t.title = "Sprint";
        return t;
    }()).is_ok());
    CHECK(shell.open_tab([&] {
        TabState t;
        t.tab_id = 2;
        t.session_id = 20;
        t.group = TabGroup::Ai;
        t.title = "Emma";
        return t;
    }()).is_ok());
    CHECK(shell.select_tab(2, 1.0).is_ok());

    WidgetTree ui;
    WidgetNode root;
    root.kind = WidgetKind::Column;
    const std::uint32_t root_id = ui.add_node(std::move(root));
    WidgetNode composer;
    composer.kind = WidgetKind::Composer;
    composer.label = "Active prompt";
    composer.focusable = true;
    composer.interactive = true;
    const std::uint32_t composer_id = ui.add_node(std::move(composer), root_id);
    shell.set_panel_tree(0, std::move(ui));
    shell.renderer().set_prompt_widget_id(composer_id);
    shell.renderer().set_focused_widget_id(composer_id);
    CHECK(shell.render_active_frame().focused_widget_id == composer_id);

    // Invalid names rejected cleanly
    CHECK(!shell.open_ai_named_session(40, 200, "", "empty name").is_ok());
    CHECK(!shell.open_ai_named_session(40, 200, "   ", "blank name").is_ok());
    CHECK(!shell.open_ai_named_session(40, 200, std::string(65, 'a'), "too long").is_ok());

    // Valid AI-opened named session creates short lowercase tab without stealing focus or switching session
    CHECK(shell.open_ai_named_session(40, 200, "  Hydrogen Pro ", "Investigate kernel race").is_ok());
    CHECK(shell.tab_strip().active_tab_id() == 2);
    CHECK(shell.renderer().focused_widget_id() == composer_id);
    CHECK(shell.responsive_metrics().show_phone_back_bar);

    const TabState* hydro = shell.tab_strip().find_tab(40);
    CHECK(hydro != nullptr);
    CHECK(hydro->group == TabGroup::Ai);
    CHECK(hydro->title == "hydrogen pro");
    CHECK(hydro->session_id == 200);
    CHECK(hydro->ai_opened_secondary);
    CHECK(!hydro->auto_close_on_turn_end);
    CHECK(hydro->brief == "Investigate kernel race");

    // Start work on secondary session, then finish its turn -> MUST NOT auto-close!
    shell.cursor_for_session(200).apply_sync_cursor(sync_ns::CursorState::Working, 2, false);
    AnimationPolicy anim;
    shell.cursor_for_session(200).tick(0.05, anim);
    CHECK(shell.cursor_for_session(200).state().look == sync_ns::CursorLook::Pulse);
    CHECK(shell.tab_strip().set_tab_activity(40, 2, 1).is_ok());

    shell.on_ai_turn_finished(200);
    CHECK(shell.cursor_for_session(200).state().look != sync_ns::CursorLook::Pulse);
    const TabState* after_turn = shell.tab_strip().find_tab(40);
    CHECK(after_turn != nullptr);
    CHECK(after_turn->working_agents == 0);
    CHECK(after_turn->title == "hydrogen pro");
    CHECK(shell.tab_strip().active_tab_id() == 2);
    CHECK(shell.renderer().focused_widget_id() == composer_id);

    // Must survive L7 Engine handover roundtrip intact
    const auto blob = shell.save_handover();
    WindowShell restored(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(restored.restore_handover(store_ns::ByteSpan(blob)).is_ok());
    CHECK(restored.tab_strip().active_tab_id() == 2);
    const TabState* r_hydro = restored.tab_strip().find_tab(40);
    CHECK(r_hydro != nullptr);
    CHECK(r_hydro->title == "hydrogen pro");
    CHECK(r_hydro->ai_opened_secondary);
    CHECK(!r_hydro->auto_close_on_turn_end);
    CHECK(r_hydro->brief == "Investigate kernel race");
}

void test_transcript_find_input_navigation_and_highlights() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Desktop, 340.0f, 260.0f);
    TabState ai;
    ai.tab_id = 10;
    ai.session_id = 100;
    ai.group = TabGroup::Ai;
    ai.title = "AI";
    CHECK(shell.open_tab(ai).is_ok());
    TabState other = ai;
    other.tab_id = 20;
    other.session_id = 200;
    other.group = TabGroup::Terminal;
    CHECK(shell.open_tab(other).is_ok());
    WidgetTree tree;
    WidgetNode slot;
    slot.kind = WidgetKind::Scroll;
    slot.session_transcript = true;
    (void)tree.add_node(std::move(slot));
    shell.set_panel_tree(0u, std::move(tree));

    auto& transcript = shell.transcript_for_session(ai.session_id);
    transcript.append_person_message("older match");
    for (int i = 0; i < 90; ++i) transcript.append_person_message("filler");
    transcript.append_tool_line("hidden match");
    transcript.append_streaming_ai(1, "newer MATCH and match");
    transcript.set_scroll_y(0);

    const auto has_text = [](const RenderedFrame& frame, std::string_view expected) {
        for (std::size_t i = 0; i < frame.cmd_count; ++i) {
            if (frame.cmds[i].text == expected) return true;
        }
        return false;
    };
    const auto highlight = [](const RenderedFrame& frame, std::uint32_t color) {
        for (std::size_t i = 0; i < frame.cmd_count; ++i) {
            const auto& cmd = frame.cmds[i];
            if (cmd.kind == DrawCmdKind::FillRect && cmd.rgba == color) return cmd.rect;
        }
        return Rect{};
    };

    (void)shell.key_press(KeyEvent{KeyCode::CharF, false, true}, 0.0);
    CHECK(shell.insert_committed_text("match", 0.0));
    auto frame = shell.render_active_frame();
    CHECK(has_text(frame, "3 of 3"));
    CHECK(has_text(frame, "newer MATCH and match"));
    const Rect current = highlight(frame, 0xc77a1affu);
    const Rect other_hit = highlight(frame, 0x5c4a12ffu);
    CHECK(current.w == 5 * SessionTranscript::kViewportCellWidth);
    CHECK(other_hit.w == current.w);
    CHECK(other_hit.x < current.x);
    CHECK(transcript.scroll_y() > 0.0f);
    CHECK(shell.draft_for_session(ai.session_id).text.empty());

    (void)shell.key_press(KeyEvent{KeyCode::Enter}, 1.0);
    frame = shell.render_active_frame();
    CHECK(has_text(frame, "1 of 3"));
    CHECK(has_text(frame, "older match"));
    (void)shell.key_press(KeyEvent{KeyCode::CharG, true, true}, 2.0);
    frame = shell.render_active_frame();
    CHECK(has_text(frame, "3 of 3"));

    bool clicked = false;
    for (std::size_t i = 0; i < frame.hit_count; ++i) {
        if (frame.hits[i].action_id != "transcript_find_previous") continue;
        const Rect button = frame.hits[i].rect;
        (void)shell.click(button.x + 1, button.y + 1, 2.5);
        clicked = true;
        break;
    }
    CHECK(clicked);
    CHECK(has_text(shell.render_active_frame(), "2 of 3"));
    (void)shell.key_press(KeyEvent{KeyCode::CharF, false, true}, 3.0);
    CHECK(shell.insert_committed_text("absent", 3.0));
    CHECK(has_text(shell.render_active_frame(), "No matches"));
    (void)shell.key_press(KeyEvent{KeyCode::Escape}, 4.0);
    CHECK(!shell.insert_transcript_find_text("draft text"));
    CHECK(!has_text(shell.render_active_frame(), "No matches"));

    (void)shell.key_press(KeyEvent{KeyCode::CharF, false, true}, 5.0);
    CHECK(shell.insert_committed_text("match", 0.0));
    CHECK(shell.select_tab(other.tab_id, 6.0).is_ok());
    (void)shell.key_press(KeyEvent{KeyCode::CharF, false, true}, 7.0);
    CHECK(!shell.insert_transcript_find_text("terminal text"));
    CHECK(shell.select_tab(ai.tab_id, 8.0).is_ok());
    CHECK(!shell.insert_transcript_find_text("draft text"));
    CHECK(shell.set_tab_sessions(ai.tab_id, {ai.session_id, 300}).is_ok());
    (void)shell.key_press(KeyEvent{KeyCode::CharF, false, true}, 9.0);
    CHECK(shell.transcript_find_open());
    CHECK(shell.select_session(ai.tab_id, 300, 10.0).is_ok());
    CHECK(!shell.transcript_find_open());
    CHECK(!shell.insert_transcript_find_text("another session"));
}

// What is picked is for the session that showed when the picker opened: with another in the tab it is gone.
void test_a_picker_goes_with_its_session() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Desktop, 700.0f, 440.0f);
    TabState ai;
    ai.tab_id = 10;
    ai.session_id = 100;
    ai.group = TabGroup::Ai;
    ai.title = "Ada";
    CHECK(shell.open_tab(ai).is_ok());
    CHECK(shell.select_tab(10, 0.0).is_ok());
    CHECK(shell.set_tab_sessions(10, {100, 300}).is_ok());
    shell.set_painter_cards(true);
    CHECK(shell.open_picker("model").is_ok());
    CHECK(shell.set_tab_sessions(10, {300, 100}).is_ok());
    CHECK(shell.picker() != nullptr);
    CHECK(shell.set_tab_sessions(10, {300}).is_ok());       // the one it opened on was closed elsewhere
    CHECK(shell.picker() == nullptr);
    shell.settle_picker();
    CHECK(shell.open_picker("model").is_ok());
    CHECK(shell.set_tab_sessions(10, {300, 100}).is_ok());
    CHECK(shell.select_session(10, 100, 0.0).is_ok());
    CHECK(shell.picker() == nullptr);
    shell.settle_picker();
    CHECK(shell.select_session(10, 300, 0.0).is_ok());
    CHECK(shell.picker() == nullptr);                       // and does not come back
    // A new session's page that becomes the session keeps it.
    CHECK(shell.open_picker("model").is_ok());
    CHECK(shell.set_tab_sessions(10, {301, 100}).is_ok());
    shell.tab_strip().find_tab_mut(10)->session_id = 301;
    shell.picker_follows(300, 301);
    CHECK(shell.picker() != nullptr);
}

// A prompt recalled in one session is its draft once another was shown: Down there leaves it.
void test_a_recalled_prompt_is_kept_over_a_session_switch() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Desktop, 700.0f, 440.0f);
    TabState ai;
    ai.tab_id = 10;
    ai.session_id = 100;
    ai.group = TabGroup::Ai;
    ai.title = "Ada";
    CHECK(shell.open_tab(ai).is_ok());
    CHECK(shell.select_tab(10, 0.0).is_ok());
    CHECK(shell.set_tab_sessions(10, {100, 300}).is_ok());
    WidgetTree ui;
    WidgetNode root;
    root.kind = WidgetKind::Column;
    const std::uint32_t root_id = ui.add_node(std::move(root));
    WidgetNode composer;
    composer.kind = WidgetKind::Composer;
    composer.label = "Active prompt";
    composer.focusable = composer.interactive = true;
    const std::uint32_t composer_id = ui.add_node(std::move(composer), root_id);
    shell.set_panel_tree(0, std::move(ui));
    shell.renderer().set_prompt_widget_id(composer_id);
    shell.renderer().set_focused_widget_id(composer_id);
    (void)shell.render_active_frame();
    shell.remember_slash_submission(100, shell.prompt_history_position(100), "/model opus");
    CHECK(shell.recall_prompt(true));
    CHECK(shell.draft_for_session(100).text == "/model opus" && shell.browsing_prompts());
    CHECK(shell.set_tab_sessions(10, {100, 300, 400}).is_ok());
    CHECK(shell.browsing_prompts());                        // another session opened: nothing changed here
    CHECK(shell.select_session(10, 300, 0.0).is_ok());
    CHECK(shell.select_session(10, 100, 0.0).is_ok());
    (void)shell.recall_prompt(false);
    CHECK(shell.draft_for_session(100).text == "/model opus");
}

// However many tabs were closed, the next window takes over what is unsent, and the newest of them can be opened again.
void test_a_handover_after_many_closed_tabs() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    TabState tab;
    tab.group = TabGroup::Ai;
    for (std::uint64_t id = 1; id <= 1031; ++id) {
        tab.tab_id = id;
        tab.session_id = 5000 + id;
        tab.title = "tab " + std::to_string(id);
        CHECK(shell.open_tab(tab).is_ok());
        if (id > 1) CHECK(shell.close_tab(id, 0.0).is_ok());
    }
    shell.draft_for_session(5001).text = "not sent";
    const auto all = shell.tab_strip().undo_tabs();
    CHECK(all.size() == 1030);
    WindowShell next(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(next.restore_handover(shell.save_handover()).is_ok());
    CHECK(next.draft_for_session(5001).text == "not sent");
    const auto kept = next.tab_strip().undo_tabs();
    CHECK(kept.size() == 1024 && kept.back().tab_id == all.back().tab_id && kept.front().tab_id == all[6].tab_id);
}

// Every prompt with words in it is handed over, however many there are, and none of the empty ones.
void test_a_handover_of_many_prompts() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    for (std::uint64_t session = 1; session <= 5000; ++session) (void)shell.draft_for_session(session);
    shell.draft_for_session(7).text = "not sent";
    WindowHandoverState state;
    CHECK(decode_window_handover(shell.save_handover(), state).is_ok());
    CHECK(state.session_drafts.size() == 1 && state.session_drafts[7].text == "not sent");
    for (std::uint64_t session = 1; session <= 5000; ++session) shell.draft_for_session(session).text = "words";
    CHECK(decode_window_handover(shell.save_handover(), state).is_ok());
    CHECK(state.session_drafts.size() == 5000);
}

void test_transcript_follows_and_jumps_per_session() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Desktop, 700.0f, 440.0f);
    TabState first;
    first.tab_id = 10;
    first.session_id = 100;
    first.group = TabGroup::Ai;
    first.title = "First";
    CHECK(shell.open_tab(first).is_ok());
    TabState second = first;
    second.tab_id = 20;
    second.session_id = 200;
    second.title = "Second";
    CHECK(shell.open_tab(second).is_ok());
    CHECK(shell.select_tab(first.tab_id, 0.0).is_ok());

    const auto set_transcript_slot = [](WindowShell& window) {
        WidgetTree tree;
        WidgetNode slot;
        slot.kind = WidgetKind::Scroll;
        slot.session_transcript = true;
        (void)tree.add_node(std::move(slot));
        window.set_panel_tree(0u, std::move(tree));
    };
    set_transcript_slot(shell);
    const auto has_text = [](const RenderedFrame& frame, std::string_view text) {
        for (std::size_t i = 0; i < frame.cmd_count; ++i) {
            const auto& cmd = frame.cmds[i];
            if ((cmd.kind == DrawCmdKind::TranscriptLine || cmd.kind == DrawCmdKind::TextRun) &&
                cmd.text == text) return true;
        }
        return false;
    };
    const auto jump_target = [](const RenderedFrame& frame) {
        for (std::size_t i = 0; i < frame.hit_count; ++i) {
            if (frame.hits[i].role == HitRole::TranscriptLatest) return frame.hits[i].rect;
        }
        return Rect{};
    };

    auto& tx = shell.transcript_for_session(first.session_id);
    for (int i = 0; i < 100; ++i) tx.append_person_message("history " + std::to_string(i));
    tx.append_streaming_ai(1, "first tail");
    auto frame = shell.render_active_frame();
    CHECK(has_text(frame, "first tail"));
    CHECK(!has_text(frame, "history 0"));
    CHECK(jump_target(frame).w == 0.0f);

    tx.scroll_to(0.0f, 1000.0f);
    frame = shell.render_active_frame();
    CHECK(has_text(frame, "history 0"));
    CHECK(has_text(frame, "Jump to latest"));

    auto& other_tx = shell.transcript_for_session(second.session_id);
    other_tx.append_person_message("second transcript");
    CHECK(shell.select_tab(second.tab_id, 1.0).is_ok());
    tx.append_streaming_ai(1, " expanded");
    frame = shell.render_active_frame();
    CHECK(has_text(frame, "second transcript"));
    CHECK(jump_target(frame).w == 0.0f);

    CHECK(shell.select_tab(first.tab_id, 2.0).is_ok());
    frame = shell.render_active_frame();
    CHECK(has_text(frame, "history 0"));
    CHECK(!has_text(frame, "first tail expanded"));
    CHECK(has_text(frame, "New messages"));
    const Rect target = jump_target(frame);
    CHECK(target.w > 0.0f);

    // A hit from an older frame cannot jump the newly selected session.
    CHECK(shell.select_tab(second.tab_id, 3.0).is_ok());
    CHECK(shell.click(target.x + 2.0f, target.y + 2.0f, 3.0).kind == UiActionKind::None);
    CHECK(tx.has_unread_tail());
    CHECK(shell.select_tab(first.tab_id, 4.0).is_ok());

    const auto handover = shell.save_handover();
    WindowShell restored(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    restored.set_viewport(FormFactor::Desktop, 700.0f, 440.0f);
    CHECK(restored.restore_handover(handover).is_ok());
    set_transcript_slot(restored);
    frame = restored.render_active_frame();
    CHECK(has_text(frame, "New messages"));
    CHECK(has_text(frame, "history 0"));
    const Rect restored_target = jump_target(frame);
    CHECK(restored_target.w > 0.0f);
    CHECK(restored.click(restored_target.x + 2.0f, restored_target.y + 2.0f, 5.0).kind ==
          UiActionKind::JumpToTranscriptLatest);
    frame = restored.render_active_frame();
    CHECK(has_text(frame, "first tail expanded"));
    CHECK(jump_target(frame).w == 0.0f);

    auto& restored_tx = restored.transcript_for_session(first.session_id);
    CHECK(!restored_tx.has_unread_tail());
    for (int i = 0; i < 40; ++i) restored_tx.append_streaming_ai(1, "\n\nnew tail");
    frame = restored.render_active_frame();
    CHECK(has_text(frame, "new tail"));
    CHECK(!has_text(frame, "first tail expanded"));

    const auto viewport = restored_tx.viewport(HideModeConfig{}, 500.0f, 200.0f);
    restored_tx.scroll_to(viewport.max_scroll_y - 1.0f, viewport.max_scroll_y);
    restored_tx.append_streaming_ai(1, "\n\nyet another line");
    CHECK(restored_tx.has_unread_tail());
    restored_tx.scroll_to(viewport.max_scroll_y + 30.0f, viewport.max_scroll_y);
    CHECK(!restored_tx.has_unread_tail());
    CHECK(has_text(restored.render_active_frame(), "yet another line"));
}

void test_transcript_sync_tail_distinguishes_sealing_from_growth() {
    SessionTranscript tx;
    tx.append_streaming_ai(1, "visible text");
    tx.set_scroll_y(0.0f);
    SessionTranscript sealed;
    sealed.append_streaming_ai(1, "visible text");
    sealed.finish_ai_turn(1);
    tx.adopt_synced_content(std::move(sealed));
    CHECK(!tx.has_unread_tail());

    SessionTranscript growing;
    growing.append_streaming_ai(1, "visible text");
    growing.finish_ai_turn(1);
    growing.append_streaming_ai(2, "new text");
    tx.adopt_synced_content(std::move(growing));
    CHECK(tx.has_unread_tail());
    CHECK(tx.scroll_y() == 0.0f);
}

void test_transcript_viewport_anchors_hide_toggle() {
    SessionTranscript transcript;
    transcript.append_person_message("before");
    transcript.append_tool_line("hidden");
    transcript.append_person_message("surviving");
    for (int i = 0; i < 10; ++i) transcript.append_person_message("after");

    HideModeConfig shown;
    shown.enabled = false;
    HideModeConfig hidden;
    hidden.enabled = true;
    const float pitch = SessionTranscript::kViewportLineHeight;
    transcript.set_scroll_y(pitch + 2);
    CHECK(transcript.viewport(shown, 100, pitch * 2).scroll_y == pitch + 2);
    const auto toggled = transcript.viewport(hidden, 100, pitch * 2);
    CHECK(toggled.scroll_y == pitch);
    CHECK(transcript.viewport_line(toggled.first_line) == "surviving");
    CHECK(transcript.viewport(shown, 100, pitch * 2).scroll_y == 2 * pitch);
}

void test_transcript_slot_virtualizes_a_long_reply() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Desktop, 700.0f, 440.0f);
    TabState first;
    first.tab_id = 10;
    first.session_id = 100;
    first.group = TabGroup::Ai;
    first.title = "First";
    CHECK(shell.open_tab(first).is_ok());
    TabState second = first;
    second.tab_id = 20;
    second.session_id = 200;
    second.title = "Second";
    CHECK(shell.open_tab(second).is_ok());
    CHECK(shell.select_tab(first.tab_id, 0.0).is_ok());

    SessionTranscript& tx = shell.transcript_for_session(first.session_id);
    for (int i = 0; i < 10000; ++i) tx.append_person_message("old entry");
    std::string tail;
    for (int i = 0; i < 4096; ++i) tail += "long reply row " + std::to_string(i) + "\n";
    tx.append_streaming_ai(1, tail);
    tx.set_scroll_y(10000.0f * SessionTranscript::kViewportLineHeight);
    shell.transcript_for_session(second.session_id).append_person_message("second conversation");

    WidgetTree tree;
    WidgetNode slot;
    slot.kind = WidgetKind::Scroll;
    slot.session_transcript = true;
    (void)tree.add_node(std::move(slot));
    shell.set_panel_tree(0u, std::move(tree));
    auto frame = shell.render_active_frame();
    std::size_t line_count = 0;
    std::string drawn_tail;
    for (std::size_t i = 0; i < frame.cmd_count; ++i) {
        const auto& cmd = frame.cmds[i];
        if (cmd.kind != DrawCmdKind::TranscriptLine) continue;
        drawn_tail += cmd.text;
        ++line_count;
    }
    // Soft-break join: the 4096 source rows are one flowing AI paragraph in the viewport;
    // virtualization still bounds the drawn rows, starting from the first row.
    CHECK(line_count > 0 && line_count < 32);
    auto expected = tail;
    std::replace(expected.begin(), expected.end() - 1, '\n', ' ');
    CHECK(tx.viewport_entry(10000).second == expected);
    CHECK(!drawn_tail.empty() && expected.compare(0, drawn_tail.size(), drawn_tail) == 0);
    std::size_t bytes = 0;
    for (std::size_t row = 10000; bytes < expected.size() - 1; ++row) {
        const auto range = tx.viewport_line_range(row);
        if (range.end <= bytes) break;
        CHECK(range.begin == bytes && tx.viewport_line(row) == expected.substr(bytes, range.end - bytes));
        bytes = range.end;
    }
    CHECK(bytes == expected.size() - 1);

    CHECK(shell.select_tab(second.tab_id, 1.0).is_ok());
    frame = shell.render_active_frame();
    line_count = 0;
    for (std::size_t i = 0; i < frame.cmd_count; ++i) {
        const auto& cmd = frame.cmds[i];
        if (cmd.kind != DrawCmdKind::TranscriptLine) continue;
        CHECK(cmd.text == "second conversation");
        ++line_count;
    }
    CHECK(line_count == 1);
}

void test_r243_streaming_command_ordering() {
    SessionTranscript tx;
    tx.append_person_message("Check telemetry and wait for sub-agents.");

    // AI opens turn 100 and streams a visible wall of text while still holding sub-agents open.
    tx.begin_ai_turn(100);
    tx.append_streaming_ai(100, "First wall of streaming text shown on screen.");
    tx.append_streaming_ai(100, "\n\nSecond paragraph already displayed.");
    CHECK(tx.has_open_turn());
    CHECK(!tx.streaming_text().empty());

    // User runs /model then /usage while turn 100 is STILL open!
    tx.append_command_notice("**Model** switched to Gemini 4 Carbon", true, "antigravity");
    sync_ns::SessionMeter meter;
    meter.session_id = 42;
    meter.harness = "antigravity";
    meter.context_used = 128000;
    meter.context_size = 1000000;
    meter.input_tokens = 90000;
    meter.output_tokens = 14000;
    meter.cached_read_tokens = 60000;
    meter.quota_windows.push_back({"Cloud Code", 75, 60});
    tx.append_command_notice(format_antigravity_usage(meter), true, "antigravity", &meter);

    // Command outputs MUST be strictly BELOW already-shown streaming text!
    const auto mid_entries = tx.rendered_entries();
    CHECK(mid_entries.size() == 4);
    CHECK(mid_entries[0].kind == TranscriptEntryKind::Person);
    CHECK(mid_entries[1].kind == TranscriptEntryKind::Ai && mid_entries[1].closed);
    CHECK(mid_entries[1].text.find("First wall of streaming text") != std::string::npos);
    CHECK(mid_entries[1].text.find("Second paragraph already displayed") != std::string::npos);
    CHECK(mid_entries[2].kind == TranscriptEntryKind::Notice &&
          mid_entries[2].text.find("**Model** switched") != std::string::npos);
    CHECK(mid_entries[3].kind == TranscriptEntryKind::Notice &&
          mid_entries[3].text.find("**Usage**") != std::string::npos);
    CHECK(tx.streaming_text().empty());
    CHECK(tx.has_open_turn());

    // Subsequent text in the still-open turn appears strictly BELOW the command outputs!
    tx.append_streaming_ai(100, "Sub-agents finished after commands.");
    const auto late_entries = tx.rendered_entries();
    CHECK(late_entries.size() == 5);
    CHECK(late_entries[4].kind == TranscriptEntryKind::Ai && !late_entries[4].closed && late_entries[4].continues);
    CHECK(late_entries[4].text == "Sub-agents finished after commands.");

    tx.finish_ai_turn(100);
    CHECK(!tx.has_open_turn());

    const auto blocks = tx.rendered_blocks();
    std::size_t idx_pre = blocks.size(), idx_model = blocks.size(), idx_usage = blocks.size(), idx_post = blocks.size();
    for (const auto& b : blocks) {
        if (b.rendered_text.find("Second paragraph already displayed") != std::string::npos) idx_pre = b.block_index;
        if (b.rendered_text.find("switched to Gemini 4 Carbon") != std::string::npos) idx_model = b.block_index;
        if (b.rendered_text.find("Usage 25% used") != std::string::npos) idx_usage = b.block_index;
        if (b.rendered_text.find("Sub-agents finished after commands") != std::string::npos) idx_post = b.block_index;
    }
    CHECK(idx_pre < blocks.size() && idx_model < blocks.size() && idx_usage < blocks.size() && idx_post < blocks.size());
    CHECK(idx_pre < idx_model && idx_model < idx_usage && idx_usage < idx_post);
}

void test_client_session_selection_in_one_ai_tab() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Desktop, 1000.0f, 780.0f);
    TabState ai;
    ai.tab_id = 1;
    ai.session_id = 11;
    ai.title = "Emma";
    CHECK(shell.open_tab(ai).is_ok());
    TabState second_ai = ai;
    second_ai.tab_id = 2;
    second_ai.session_id = 21;
    second_ai.title = "Rowan";
    CHECK(shell.open_tab(second_ai).is_ok());
    CHECK(shell.set_tab_sessions(1, {11, 12, 13}).is_ok());
    CHECK(shell.set_tab_sessions(2, {21, 22}).is_ok());

    shell.draft_for_session(11).text = "draft belonging to session 11";
    WidgetTree tree;
    WidgetNode composer;
    composer.kind = WidgetKind::Composer;
    composer.focusable = true;
    (void)tree.add_node(std::move(composer));
    shell.set_panel_tree(0, std::move(tree));
    const auto depicts_first_draft = [](const RenderedFrame& frame) {
        return std::any_of(frame.cmds, frame.cmds + frame.cmd_count, [](const DrawCmd& cmd) {
            return cmd.text == "draft belonging to session 11";
        });
    };
    CHECK(depicts_first_draft(shell.render_active_frame(1)));

    CHECK(shell.step_session(1, -1, 0.0, false).is_ok());
    CHECK(shell.pending_session(1) == 11);
    CHECK(shell.step_session(1, -1).is_ok());
    CHECK(shell.pending_session(1) == 13);
    CHECK(shell.tab_strip().active_tab()->session_id == 11);
    CHECK(shell.step_session(1, 1).is_ok());
    CHECK(shell.pending_session(1) == 11);
    CHECK(shell.step_session(1, 1).is_ok());
    CHECK(shell.pending_session(1) == 12);
    shell.close_tab_menu();
    CHECK(shell.pending_session(1) == 0);
    CHECK(shell.tab_strip().active_tab()->session_id == 11);

    CHECK(shell.step_session(1, 1).is_ok());
    CHECK(!shell.step_session(2, -1).is_ok());
    CHECK(!shell.select_session(1, 21, 0.0).is_ok());
    CHECK(!shell.set_tab_sessions(1, {11, 11}).is_ok());
    CHECK(shell.pending_session(1) == 12);
    CHECK(shell.commit_session_selection(1, 0.0).is_ok());
    CHECK(shell.tab_strip().active_tab_id() == 1);
    CHECK(shell.tab_strip().active_tab()->session_id == 12);
    CHECK(shell.tab_strip().active_tab()->title == "Emma");
    CHECK(shell.active_tab_menu() == TabMenuKind::None);
    CHECK(!depicts_first_draft(shell.render_active_frame(2)));
    CHECK(shell.select_session(1, 11, 0.0).is_ok());
    CHECK(depicts_first_draft(shell.render_active_frame(3)));

    CHECK(shell.step_session(1, 1).is_ok());
    CHECK(shell.set_tab_sessions(1, {13, 11}).is_ok());
    CHECK(shell.active_tab_menu() == TabMenuKind::None);
    CHECK(shell.tab_strip().active_tab()->session_id == 11);
    CHECK(shell.step_session(1, 1).is_ok());
    CHECK(shell.pending_session(1) == 13);
    CHECK(shell.commit_session_selection(1, 0.0).is_ok());
    CHECK(shell.set_tab_sessions(1, {11, 13}).is_ok());
    CHECK(shell.tab_strip().active_tab()->session_id == 13);

    WindowShell swapped(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    const auto saved = shell.save_handover();
    CHECK(swapped.restore_handover(saved).is_ok());
    CHECK(swapped.tab_strip().active_tab()->session_id == 13);
    CHECK(swapped.set_tab_sessions(1, {11, 13}).is_ok());
    CHECK(swapped.tab_strip().active_tab()->session_id == 13);
    CHECK(swapped.set_tab_sessions(1, {14, 13, 12, 11}).is_ok());
    CHECK(swapped.set_tab_sessions(1, {14, 12, 11}).is_ok());
    CHECK(swapped.tab_strip().active_tab()->session_id == 12);
    CHECK(swapped.set_tab_sessions(1, {11}).is_ok());
    CHECK(swapped.tab_strip().active_tab()->session_id == 11);
    CHECK(swapped.step_session(1, 1).is_ok());
    CHECK(swapped.pending_session(1) == 11);
    CHECK(swapped.commit_session_selection(1, 0.0).is_ok());
    CHECK(swapped.set_tab_sessions(1, {}).is_ok());
    CHECK(!swapped.step_session(1, 1).is_ok());
    CHECK(swapped.tab_strip().active_tab()->session_id == 0);
}

static std::string sink;
static bool mock_write(std::string_view data) {
    sink = data;
    return true;
}
static bool mock_refuse(std::string_view) { return false; }


static void test_logical_selection() {
    SessionTranscript direct;
    HideModeConfig hide;
    SessionTranscript list;
    list.append_streaming_ai(1, "abc\r\n1");
    (void)list.viewport(hide, 480, 256);
    CHECK(list.begin_viewport_selection(0, 32));
    list.extend_viewport_selection(0, 40);
    CHECK(list.copy_viewport_selection().plain_text == "1");
    list.append_streaming_ai(1, ". item");
    (void)list.viewport(hide, 480, 256);
    CHECK(list.viewport_line(1) == "1. item");
    CHECK(list.copy_viewport_selection().plain_text == "1");
    direct.append_person_message("abcdef\n42");
    direct.append_tool_line("hidden");
    direct.begin_ai_turn(90);
    direct.append_streaming_ai(90, "é🙂x\nsecond");
    CHECK(direct.viewport(hide, 24, 120).line_count == 7u);
    CHECK(direct.begin_viewport_selection(3u, 16));
    direct.extend_viewport_selection(0u, 8);
    CHECK(direct.viewport_selection_cells(0) == std::make_pair(1.0f, 3.0f));
    CHECK(direct.viewport_selection_cells(3) == std::make_pair(0.0f, 2.0f));
    CHECK(direct.copy_viewport_selection().plain_text == "bcdef\n42\né🙂");
    direct.append_streaming_ai(90, " continued");
    CHECK(direct.viewport(hide, 160, 120).line_count == 3u);
    CHECK(direct.copy_viewport_selection().plain_text == "bcdef\n42\né🙂");
    direct.finish_ai_turn(90);
    (void)direct.viewport(hide, 160, 120);
    CHECK(direct.copy_viewport_selection().plain_text == "bcdef\n42\né🙂");

    hide.enabled = false;
    (void)direct.viewport(hide, 160, 120);
    CHECK(direct.copy_viewport_selection().plain_text == "bcdef\n42\nhidden\né🙂");

    SessionTranscript next;
    next.append_person_message("different content");
    direct.adopt_synced_content(std::move(next));
    (void)direct.viewport(hide, 160, 120);
    CHECK(!direct.copy_viewport_selection().has_content);

    SessionTranscript empty;
    CHECK(!empty.begin_viewport_selection(0, 0));
    empty.append_person_message("foo");
    (void)empty.viewport(hide, 100, 60);
    CHECK(empty.begin_viewport_selection(0, 8));
    CHECK(!empty.copy_viewport_selection().has_content);
}

static void test_window_drag_and_copy() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, true);
    const auto attempt = shell.client_lock().prompt();
    CHECK(shell.client_lock().answer(attempt, LockAnswer::Granted, 0));
    shell.set_viewport(FormFactor::Desktop, 400, 240);
    TabState tab;
    tab.tab_id = 10;
    tab.session_id = 100;
    tab.group = TabGroup::Ai;
    tab.title = "one";
    CHECK(shell.open_tab(tab).is_ok());
    CHECK(shell.select_tab(tab.tab_id, 0).is_ok());

    auto& transcript = shell.transcript_for_session(tab.session_id);
    for (int i = 0; i < 100; ++i) transcript.append_person_message("row " + std::to_string(i));
    transcript.set_scroll_y(0);
    WidgetTree tree;
    WidgetNode column;
    column.kind = WidgetKind::Column;
    const auto root = tree.add_node(column);
    WidgetNode slot;
    slot.kind = WidgetKind::Scroll;
    slot.session_transcript = true;
    const auto slot_index = tree.add_node(slot, root);
    WidgetNode composer;
    composer.kind = WidgetKind::Composer;
    composer.focusable = true;
    composer.interactive = true;
    composer.style.fixed_h = 25;
    const auto composer_index = tree.add_node(composer, root);
    shell.renderer().set_prompt_widget_id(composer_index);
    shell.renderer().set_focused_widget_id(composer_index);
    shell.set_panel_tree(0, std::move(tree));
    auto frame = shell.render_active_frame();
    CHECK(!frame.locked);
    CHECK(shell.focused_composer_session() == tab.session_id);
    Rect first;
    for (std::size_t i = 0; i < frame.cmd_count; ++i) {
        if (frame.cmds[i].kind == DrawCmdKind::TranscriptLine) {
            first = frame.cmds[i].rect;
            break;
        }
    }
    CHECK(first.w > 40);
    (void)shell.click(first.x + 8, first.y + 2, 0.1);
    // Unified engine reapplies the same viewport before rendering every frame.
    shell.set_viewport(FormFactor::Desktop, 400, 240);
    (void)shell.render_active_frame();
    CHECK(shell.renderer().focused_widget_id() == slot_index);
    CHECK(shell.focused_composer_session() == 0);
    CHECK(shell.update_transcript_drag(first.x + 8, first.y + 52, false, 0.2));
    frame = shell.render_active_frame();
    bool highlight = false;
    for (std::size_t i = 0; i < frame.cmd_count; ++i) {
        const auto& command = frame.cmds[i];
        if (command.kind == DrawCmdKind::FillRect && command.rect.x == first.x + 8 &&
            command.rect.y == first.y && command.rect.w == 32.0f) highlight = true;
    }
    CHECK(highlight);

    CHECK(shell.scroll_transcript_at(first.x + 8, first.y + 2, -800, 0.3));
    CHECK(shell.update_transcript_drag(first.x + 16, first.y + 2, true, 0.4));
    CHECK(!shell.update_transcript_drag(first.x + 1, first.y + 2, false, 0.5));
    CHECK(!shell.transfer_transcript_selection(0.5, mock_refuse));
    CHECK(shell.transfer_transcript_selection(0.6, mock_write));
    std::string expected = "ow 0\n";
    for (int i = 1; i < 40; ++i) expected += "row " + std::to_string(i) + "\n";
    expected += "ro";
    CHECK(sink == expected);


    shell.relock(LockReason::Manual);
    CHECK(!shell.transfer_transcript_selection(0.7, mock_write));
    CHECK(sink == expected);
}


void test_r244_antigravity_usage_reporting() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "r244-usage", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::SessionCursorEngine engine(*store);
    CHECK(engine.open().is_ok());
    CHECK(engine.register_session("emma", 55, true).is_ok());

    sync_ns::SessionMeter meter;
    meter.session_id = 55;
    meter.harness = "antigravity";
    meter.account = "glenn@example.com";
    meter.model = "gemini-4-carbon";
    meter.context_used = 256000;
    meter.context_size = 1000000;
    meter.input_tokens = 410000;
    meter.output_tokens = 52000;
    meter.cached_read_tokens = 300000;
    meter.cached_write_tokens = 15000;
    meter.quota_windows.push_back(sync_ns::QuotaWindow{"Cloud Code", 84, 3600});
    meter.quota_windows.push_back(sync_ns::QuotaWindow{"G1", 62, 1800});
    CHECK(engine.set_session_meter(meter).is_ok());

    sync_ns::MemoryChannelPair ch;
    sync_ns::ServerSync srv(*store, ch.server_side());
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(ch.window_side());
    CHECK(win.send_hello().is_ok());
    pump(srv, win);

    WindowShell shell;
    CHECK(shell.open_tab([&] {
        TabState t;
        t.tab_id = 1;
        t.session_id = 55;
        t.group = TabGroup::Ai;
        t.title = "Emma";
        return t;
    }()).is_ok());
    AnimationPolicy anim;
    shell.sync_from_engine(win, sync_ns::LinkPhase::Connected, 20, 0.016, anim);

    const std::string rep = shell.format_usage_for_session(55);
    CHECK(rep == "**Usage**\nUsage 38% used");

    // Token counts alone never produce a usage card.
    sync_ns::SessionMeter no_quota;
    no_quota.session_id = 55;
    no_quota.harness = "antigravity";
    no_quota.context_used = 4096;
    no_quota.context_size = 1000000;
    no_quota.input_tokens = 5000;
    no_quota.output_tokens = 800;
    CHECK(format_antigravity_usage(no_quota).empty());
    CHECK(format_antigravity_usage(sync_ns::SessionMeter{}).empty());
    SessionTranscript empty;
    empty.append_command_notice("Antigravity does not report usage", true, "antigravity", &no_quota);
    CHECK(empty.rendered_entries().empty());

    // Legacy notice containing "Antigravity does not report usage" is scrubbed and upgraded cleanly!
    shell.append_session_command_notice(55, "**Usage**\nAntigravity does not report usage", "antigravity");
    const auto ents = shell.transcript_for_session(55).rendered_entries();
    CHECK(ents.size() == 1);
    CHECK(ents[0].text.find("Antigravity does not report usage") == std::string::npos);
    CHECK(ents[0].text == rep);
    auto& cards = shell.transcript_for_session(55);
    cards.append_command_notice("**Usage**\nWeekly 42% used\nFable 74% used", true, "claude");
    cards.append_person_message("**Usage**\nUsage 50% used");
    CHECK(cards.viewport(HideModeConfig{}, 480, 160).line_count == 5);
    CHECK(cards.viewport_line(0) == "Usage 38% used");
    CHECK(cards.viewport_line(1) == "Weekly 42% used");
    CHECK(cards.viewport_line(2) == "Fable 74% used");
    CHECK(cards.viewport_line(3) == "**Usage**");
    CHECK(cards.viewport_entry(1).second == "Weekly 42% used\nFable 74% used");
    CHECK(cards.begin_viewport_selection(1, 0));
    cards.extend_viewport_selection(2, 480);
    CHECK(cards.copy_viewport_selection().plain_text == cards.viewport_entry(1).second);
    // The shorter model name gets a visual gap only. Clicking the same
    // column must reach the first digit in both rows.
    for (std::size_t row : {1u, 2u}) {
        CHECK(cards.begin_viewport_selection(row, 7 * SessionTranscript::kViewportCellWidth));
        cards.extend_viewport_selection(row, 9 * SessionTranscript::kViewportCellWidth);
        CHECK(cards.copy_viewport_selection().plain_text == (row == 1 ? "42" : "74"));
        CHECK(cards.viewport_selection_cells(row) == std::make_pair(7.f, 9.f));
    }
    srv.stop();
}

void test_usage_balance_columns() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Desktop, 700, 440);
    TabState tab;
    tab.tab_id = 1;
    tab.session_id = 55;
    tab.group = TabGroup::Ai;
    tab.title = "Usage";
    CHECK(shell.open_tab(tab).is_ok());
    CHECK(shell.select_tab(tab.tab_id, 0).is_ok());
    WidgetTree tree;
    WidgetNode slot;
    slot.kind = WidgetKind::Scroll;
    slot.session_transcript = true;
    (void)tree.add_node(std::move(slot));
    shell.set_panel_tree(0u, std::move(tree));
    auto& tx = shell.transcript_for_session(55);
    tx.append_command_notice("**Usage**\nWeekly 9% used\nFable 100% used", true, "claude");
    const auto frame = shell.render_active_frame();
    float weekly = -1, fable = -1, nine = -1, hundred = -1;
    for (std::size_t i = 0; i < frame.cmd_count; ++i) {
        const auto& cmd = frame.cmds[i];
        if (cmd.kind != DrawCmdKind::TranscriptLine) continue;
        if (cmd.text == "Weekly") weekly = cmd.rect.x;
        if (cmd.text == "Fable") fable = cmd.rect.x;
        if (cmd.text == "9% used") nine = cmd.rect.x;
        if (cmd.text == "100% used") hundred = cmd.rect.x;
    }
    CHECK(weekly >= 0 && weekly == fable);
    CHECK(hundred > weekly && nine == hundred + 2 * SessionTranscript::kViewportCellWidth);
    CHECK(tx.viewport_cell_at(0, 7) == 9);
    CHECK(tx.viewport_cell_at(1, 6) == 7);
    (void)tx.viewport(HideModeConfig{}, 80, 160);
    CHECK(tx.viewport_balance(0).byte == std::string_view::npos);
    CHECK(tx.viewport_entry(0).second == "Weekly 9% used\nFable 100% used");
}

void test_r246_knight_rider_two_thirds_cap_badge_above_and_clamp() {
    // 1. Direct layout math: R246 2/3 (66.666667%) cap matching AI text + badge reservation + `above` at 50%..66.67%!
    const KnightRiderLayout unclipped_half = compute_knight_rider_layout(3, 600.0f, 17.3f, 4.0f);
    CHECK(!unclipped_half.clipped);
    CHECK(!unclipped_half.above);
    CHECK(unclipped_half.rendered_lamps == 3);
    CHECK(unclipped_half.overflow_count == 0);
    CHECK(unclipped_half.bar_width_pt <= 300.0f);

    // 16 lamps at pitch 21.3 = 16*17.3 + 15*4 = 336.8pt: > 50% (300pt) AND <= 2/3 (400pt) -> unclipped, `above` true!
    const KnightRiderLayout band = compute_knight_rider_layout(16, 600.0f, 17.3f, 4.0f);
    CHECK(!band.clipped);
    CHECK(band.above);
    CHECK(band.rendered_lamps == 16);
    CHECK(band.bar_width_pt > 300.0f && band.bar_width_pt <= 400.001f);

    const KnightRiderLayout clipped = compute_knight_rider_layout(40, 600.0f, 17.3f, 4.0f, 66.666667f, 41.0f, 50.0f);
    CHECK(clipped.clipped);
    CHECK(clipped.above);
    CHECK(clipped.rendered_lamps < 40);
    CHECK(clipped.rendered_lamps + clipped.overflow_count == 40);
    CHECK(clipped.drawn_width_pt <= 400.001f);  // Lamps + badge MUST stay inside 2/3 row width!
    CHECK(std::abs(clipped.max_bar_width_pt - 400.0f) < 0.01f);

    const KnightRiderLayout narrow = compute_knight_rider_layout(10, 120.0f, 17.3f, 4.0f, 66.666667f, 39.0f, 50.0f);
    CHECK(narrow.clipped);
    CHECK(narrow.drawn_width_pt <= 80.01f);
    CHECK(narrow.rendered_lamps + narrow.overflow_count == 10);

    // v1.0.44 (d25197c2): Large fleet counts (100 and 1025 = 1024 default sub-agents + 1 root) clamp cleanly <= 2/3!
    const KnightRiderLayout fleet_100 = compute_knight_rider_layout(100u, 1200.0f, 17.3f, 4.0f, 66.666667f, 36.0f, 50.0f);
    CHECK(fleet_100.clipped && fleet_100.above);
    CHECK(fleet_100.rendered_lamps + fleet_100.overflow_count == 100u);
    CHECK(fleet_100.drawn_width_pt <= 800.01f);
    const KnightRiderLayout fleet_1025 = compute_knight_rider_layout(1025u, 1200.0f, 17.3f, 4.0f, 66.666667f, 44.0f, 50.0f);
    CHECK(fleet_1025.clipped && fleet_1025.above);
    CHECK(fleet_1025.rendered_lamps + fleet_1025.overflow_count == 1025u);
    CHECK(fleet_1025.drawn_width_pt <= 800.01f);

    // Aurora's ceiling: cap active_child_agents at kMaxChildAgents (4096) -> kMaxActiveAgents (4097) with zero wrap!
    CHECK(clamp_active_child_agents(0u) == 0u);
    CHECK(clamp_active_child_agents(4096u) == 4096u);
    CHECK(clamp_active_child_agents(UINT32_MAX) == kMaxChildAgents);
    const KnightRiderLayout max_cap = compute_knight_rider_layout(UINT32_MAX, 600.0f, 17.3f, 4.0f, 66.666667f, 57.0f, 50.0f);
    CHECK(max_cap.requested_agents == kMaxActiveAgents);
    CHECK(max_cap.clipped);
    CHECK(max_cap.rendered_lamps + max_cap.overflow_count == kMaxActiveAgents);
    CHECK(max_cap.drawn_width_pt <= 400.01f);

    // 2. KnightRiderBar state carries 2/3 capped lamp count, `person_bubbles_above`, & "+N" grey popup text
    KnightRiderBar bar;
    bar.set_row_width(400.0f, 1.0f);  // 2/3 budget = 266.67pt; > 200pt moves person bubbles above!
    bar.apply_sync_cursor(sync_ns::CursorState::Working, 25);
    CHECK(bar.state().requested_agents == 25);
    CHECK(bar.state().clipped);
    CHECK(bar.state().person_bubbles_above);
    CHECK(bar.state().lamp_count < 25);
    CHECK(bar.state().bar_width_pt <= 266.67f);
    CHECK(bar.state().overflow_count == 25 - bar.state().lamp_count);
    CHECK(bar.state().overflow_popup_text == "+" + std::to_string(bar.state().overflow_count));

    bar.apply_sync_cursor(sync_ns::CursorState::Working, UINT32_MAX);
    CHECK(bar.state().requested_agents == kMaxActiveAgents);
    CHECK(bar.state().lamp_count + bar.state().overflow_count == kMaxActiveAgents);

    // 3. WidgetRenderer emits <= 2/3 width KnightRiderLamps + little grey BadgePill strictly inside 2/3 cap!
    WidgetTree tree;
    WidgetNode root;
    root.kind = WidgetKind::Column;
    root.style.padding = 0.0f;
    const std::uint32_t root_id = tree.add_node(std::move(root));

    WidgetNode kr_clipped;
    kr_clipped.kind = WidgetKind::KnightRider;
    kr_clipped.style.fixed_h = 28.0f;
    kr_clipped.cursor_look = sync_ns::CursorLook::Pulse;
    kr_clipped.cursor_agents = 30;
    const std::uint32_t kr_id = tree.add_node(std::move(kr_clipped), root_id);

    ChromeConfig cfg;
    const ResponsiveMetrics m = compute_responsive_metrics(cfg, FormFactor::Desktop, 600.0f, 400.0f, {}, false, false);
    ClientLock lock(600.0, false);
    WidgetRenderer renderer(128u * 1024u);
    const RenderedFrame rf = renderer.render_frame(tree, nullptr, 0, lock, m, 3);

    std::uint32_t lamp_count = 0;
    float max_lamp_right = 0.0f;
    bool found_grey_popup = false;
    DrawCmd popup_cmd{};
    for (std::size_t i = 0; i < rf.cmd_count; ++i) {
        const DrawCmd& c = rf.cmds[i];
        if (c.widget_id == kr_id && c.kind == DrawCmdKind::KnightRiderLamp) {
            ++lamp_count;
            max_lamp_right = std::max(max_lamp_right, c.rect.x + c.rect.w);
        }
        if (c.widget_id == kr_id && c.kind == DrawCmdKind::BadgePill) {
            found_grey_popup = true;
            popup_cmd = c;
        }
    }
    const float row_x = rf.boxes[kr_id].rect.x;
    const float row_w = rf.boxes[kr_id].rect.w;
    const float pill_right = popup_cmd.rect.x + popup_cmd.rect.w - row_x;
    CHECK(lamp_count < 30 && lamp_count >= 1);
    CHECK(found_grey_popup);
    CHECK(popup_cmd.rect.x >= max_lamp_right);
    CHECK(pill_right <= row_w * (2.0f / 3.0f) + 0.02f);
    CHECK(popup_cmd.rgba == 0x282A2EFFu);
    CHECK(popup_cmd.secondary_rgba == 0xAEB5BFFFu);
    CHECK(popup_cmd.text == "+" + std::to_string(30u - lamp_count));

    // When agents fit inside <= 2/3 row width, NO overflow popup is emitted!
    tree.nodes_mut()[kr_id].cursor_agents = 3;
    const RenderedFrame rf_fit = renderer.render_frame(tree, nullptr, 0, lock, m, 1);
    std::uint32_t fit_lamps = 0;
    bool fit_popup = false;
    for (std::size_t i = 0; i < rf_fit.cmd_count; ++i) {
        if (rf_fit.cmds[i].widget_id == kr_id && rf_fit.cmds[i].kind == DrawCmdKind::KnightRiderLamp) ++fit_lamps;
        if (rf_fit.cmds[i].widget_id == kr_id && rf_fit.cmds[i].kind == DrawCmdKind::BadgePill) fit_popup = true;
    }
    CHECK(fit_lamps == 3);
    CHECK(!fit_popup);
}

}  // namespace


void test_focused_composer_edits_one_session() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Desktop, 1000.0f, 780.0f);
    TabState first;
    first.tab_id = 1;
    first.session_id = 101;
    first.group = TabGroup::Ai;
    CHECK(shell.open_tab(first).is_ok());
    TabState second = first;
    second.tab_id = 2;
    second.session_id = 202;
    CHECK(shell.open_tab(second).is_ok());
    CHECK(shell.select_tab(1, 0.0).is_ok());

    WidgetTree tree;
    WidgetNode composer;
    composer.kind = WidgetKind::Composer;
    composer.focusable = true;
    const auto id = tree.add_node(std::move(composer));
    shell.set_panel_tree(1, std::move(tree));
    (void)shell.render_active_frame(1);
    shell.renderer().set_focused_widget_id(id);

    CHECK(shell.focused_composer_session() == 101);
    CHECK(shell.insert_committed_text("a😀éz", 1.0));
    auto& draft = shell.draft_for_session(101);
    CHECK(draft.caret == 8);
    CHECK(draft.selection_anchor == draft.caret);

    (void)shell.key_press(KeyEvent{KeyCode::Left, true}, 2.0);
    (void)shell.key_press(KeyEvent{KeyCode::Left, true}, 3.0);
    CHECK(draft.caret == 5);
    CHECK(shell.insert_committed_text("X", 4.0));
    CHECK(draft.text == "a😀X");
    (void)shell.key_press(KeyEvent{KeyCode::Left}, 5.0);
    (void)shell.key_press(KeyEvent{KeyCode::Backspace}, 6.0);
    CHECK(draft.text == "aX");
    (void)shell.key_press(KeyEvent{KeyCode::Enter, true}, 7.0);
    CHECK(draft.text == "a\nX");
    CHECK(draft.caret == 2 && draft.selection_anchor == 2);

    CHECK(shell.open_tab_menu(1, TabMenuKind::Picker).is_ok());
    CHECK(!shell.insert_committed_text("blocked", 8.0));
    CHECK(draft.text == "a\nX");
    CHECK(shell.select_tab(2, 9.0).is_ok());
    (void)shell.render_active_frame(2);
    shell.renderer().set_focused_widget_id(id);
    CHECK(shell.insert_committed_text("other", 10.0));
    CHECK(shell.draft_for_session(202).text == "other");
    CHECK(draft.text == "a\nX");
    shell.renderer().set_focused_widget_id(kInvalidNode);
    CHECK(!shell.insert_committed_text("unfocused", 11.0));
    shell.renderer().set_focused_widget_id(id);
    auto& other = shell.draft_for_session(202);
    other.selection_anchor = 1;
    other.caret = 4;
    shell.update_composing_text("漢", 0, 6);
    shell.update_composing_text("字", 3, 6);
    shell.update_composing_text("ignored", 1, 1);
    const auto preview = shell.render_active_frame(3);
    bool preview_visible = false;
    for (std::size_t i = 0; i < preview.cmd_count; ++i) {
        const auto& cmd = preview.cmds[i];
        if (cmd.kind == DrawCmdKind::PromptText && cmd.text == "o漢字r") preview_visible = true;
    }
    CHECK(preview_visible);
    CHECK(other.text == "other" && other.selection_anchor == 1 && other.caret == 4);
    WindowShell restored(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(restored.restore_handover(shell.save_handover()).is_ok());
    CHECK(restored.draft_for_session(202).text == "other");
    shell.update_composing_text("", 0, 0);
    CHECK(shell.insert_committed_text("語", 12.0));
    CHECK(other.text == "o語r" && other.caret == 4 && !other.has_selection());
}

void test_r248_menu_popup_picker_secret_dialog_suppress_prompt_caret_and_selection() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Desktop, 1000.0f, 780.0f);

    TabState t1;
    t1.tab_id = 1;
    t1.session_id = 101;
    t1.group = TabGroup::Ai;
    t1.title = "Emma";
    CHECK(shell.open_tab(t1).is_ok());

    TabState t2;
    t2.tab_id = 2;
    t2.session_id = 202;
    t2.group = TabGroup::Ai;
    t2.title = "Stella";
    CHECK(shell.open_tab(t2).is_ok());
    CHECK(shell.select_tab(1, 1.0).is_ok());

    DraftState& d1 = shell.draft_for_session(101);
    d1.text = "Hello selected prompt draft";
    d1.selection_anchor = 6;
    d1.caret = 14; // "selected" highlighted

    DraftState& d2 = shell.draft_for_session(202);
    d2.text = "Stella draft";
    d2.selection_anchor = 0;
    d2.caret = 6;

    auto make_tree = [](bool modal_open = false, bool select_popup_open = false) {
        WidgetTree tree;
        WidgetNode root_n;
        root_n.kind = WidgetKind::Column;
        const std::uint32_t root_id = tree.add_node(std::move(root_n));

        WidgetNode sel;
        sel.kind = WidgetKind::Select;
        sel.label = "Model";
        sel.focusable = true;
        sel.interactive = true;
        sel.menu_popup_open = select_popup_open;
        sel.style.fixed_h = 32.0f;
        (void)tree.add_node(std::move(sel), root_id);

        WidgetNode comp;
        comp.kind = WidgetKind::Composer;
        comp.action_id = "prompt_send";
        comp.focusable = true;
        comp.interactive = true;
        comp.style.fixed_h = 56.0f;
        const std::uint32_t comp_id = tree.add_node(std::move(comp), root_id);

        WidgetNode modal;
        modal.kind = WidgetKind::Modal;
        modal.label = "Confirm";
        modal.modal_open = modal_open;
        modal.style.fixed_h = 120.0f;
        (void)tree.add_node(std::move(modal), root_id);
        return std::make_pair(std::move(tree), comp_id);
    };

    auto count_prompt_visuals = [](const RenderedFrame& rf, std::uint32_t comp_id) {
        std::uint32_t carets = 0;
        std::uint32_t selections = 0;
        for (std::size_t i = 0; i < rf.cmd_count; ++i) {
            if (rf.cmds[i].widget_id != comp_id) continue;
            if (rf.cmds[i].kind == DrawCmdKind::PromptCaret) ++carets;
            if (rf.cmds[i].kind == DrawCmdKind::PromptSelection) ++selections;
        }
        return std::make_pair(carets, selections);
    };

    auto [base_tree, comp_id] = make_tree(false, false);
    shell.set_panel_tree(0, std::move(base_tree));
    shell.renderer().set_prompt_widget_id(comp_id);
    shell.renderer().set_focused_widget_id(comp_id);

    // 1. Baseline: active tab with no menu/popup draws the selection highlight and hides the caret.
    {
        const RenderedFrame rf = shell.render_active_frame(0);
        const auto [carets, selections] = count_prompt_visuals(rf, comp_id);
        CHECK(!shell.is_prompt_suppressed());
        CHECK(rf.focused_widget_id == comp_id);
        CHECK(carets == 0);
        CHECK(selections == 1);
    }

    // 2. Every tab menu kind (SessionMenu, AccountMenu, PhoneMenu, Picker, AccountServerDialog) suppresses BOTH
    //    caret and selection highlight while open, blocks Enter activation on prompt, and restores both on dismissal!
    const TabMenuKind menu_kinds[] = {
        TabMenuKind::SessionMenu,
        TabMenuKind::AccountMenu,
        TabMenuKind::PhoneMenu,
        TabMenuKind::Picker,
        TabMenuKind::AccountServerDialog,
    };
    for (TabMenuKind mk : menu_kinds) {
        CHECK(shell.open_tab_menu(1, mk).is_ok());
        CHECK(shell.is_prompt_suppressed());
        const RenderedFrame rf_open = shell.render_active_frame(1);
        const auto [open_carets, open_sels] = count_prompt_visuals(rf_open, comp_id);
        CHECK(rf_open.focused_widget_id != comp_id);
        CHECK(open_carets == 0);
        CHECK(open_sels == 0);

        KeyEvent enter_ev;
        enter_ev.key = KeyCode::Enter;
        const UiAction blocked_enter = shell.key_press(enter_ev, 2.0);
        CHECK(blocked_enter.action_id != "prompt_send");

        // Escape dismisses menu and restores focus, caret, and exact selection range!
        KeyEvent esc_ev;
        esc_ev.key = KeyCode::Escape;
        const UiAction dism = shell.key_press(esc_ev, 2.1);
        CHECK(dism.kind == UiActionKind::DismissModal);
        CHECK(!shell.is_prompt_suppressed());
        const RenderedFrame rf_restored = shell.render_active_frame(2);
        const auto [rest_carets, rest_sels] = count_prompt_visuals(rf_restored, comp_id);
        CHECK(rf_restored.focused_widget_id == comp_id);
        CHECK(rest_carets == 0);
        CHECK(rest_sels == 1);
        CHECK(shell.draft_for_session(101).text == "Hello selected prompt draft");
        CHECK(shell.draft_for_session(101).selection_anchor == 6);
        CHECK(shell.draft_for_session(101).caret == 14);
    }

    // 3. Per-tab isolation: menu open on inactive tab 2 MUST NOT suppress active tab 1's prompt!
    CHECK(shell.open_tab_menu(2, TabMenuKind::SessionMenu).is_ok());
    CHECK(!shell.is_prompt_suppressed());
    {
        const RenderedFrame rf_t1 = shell.render_active_frame(3);
        const auto [c1, s1] = count_prompt_visuals(rf_t1, comp_id);
        CHECK(c1 == 0 && s1 == 1);
    }
    // Switching to tab 2 suppresses tab 2's prompt until tab 2's menu closes!
    CHECK(shell.select_tab(2, 3.0).is_ok());
    CHECK(shell.is_prompt_suppressed());
    {
        const RenderedFrame rf_t2 = shell.render_active_frame(4);
        const auto [c2, s2] = count_prompt_visuals(rf_t2, comp_id);
        CHECK(c2 == 0 && s2 == 0);
    }
    shell.close_tab_menu(2);
    {
        const RenderedFrame rf_t2_ok = shell.render_active_frame(5);
        const auto [c2_ok, s2_ok] = count_prompt_visuals(rf_t2_ok, comp_id);
        // A tab come to has its caret at its draft's end and nothing selected (v1.0.80 src/view.cpp :7546).
        const auto* come_to = shell.tab_strip().active_tab();
        const auto& its = shell.draft_for_session(come_to->session_id);
        CHECK(!its.text.empty() && its.caret == its.text.size() && its.selection_anchor == its.caret);
        CHECK(c2_ok <= 1 && s2_ok == 0);
    }
    CHECK(shell.select_tab(1, 3.5).is_ok());
    {
        auto& back = shell.draft_for_session(101);
        CHECK(back.caret == back.text.size() && back.selection_anchor == back.caret);
        back.selection_anchor = 6;
        back.caret = 14;
    }
    shell.draft_for_session(101).selection_anchor = 6;

    // 4. Secret dialog (`open_secret_prompt`) suppresses prompt caret + selection and restores both on cancel/submit!
    CHECK(shell.open_secret_prompt(1, "emma", "default", "TEST_KEY").is_ok());
    CHECK(shell.is_prompt_suppressed());
    {
        const RenderedFrame rf_sec = shell.render_active_frame(6);
        const auto [cs, ss] = count_prompt_visuals(rf_sec, comp_id);
        CHECK(cs == 0 && ss == 0);
    }
    (void)shell.cancel_secret_dialog(false);
    {
        const RenderedFrame rf_after_sec = shell.render_active_frame(7);
        const auto [ca, sa] = count_prompt_visuals(rf_after_sec, comp_id);
        CHECK(rf_after_sec.focused_widget_id == comp_id);
        CHECK(ca == 0 && sa == 1);
    }

    // 5. Declarative WidgetKind::Modal (`modal_open = true`) and Select dropdown (`menu_popup_open = true`) also suppress!
    {
        auto [m_tree, m_comp] = make_tree(true, false);
        shell.set_panel_tree(0, std::move(m_tree));
        shell.renderer().set_prompt_widget_id(m_comp);
        const RenderedFrame rf_mod = shell.render_active_frame(8);
        const auto [cm, sm] = count_prompt_visuals(rf_mod, m_comp);
        CHECK(cm == 0 && sm == 0);

        KeyEvent esc_ev;
        esc_ev.key = KeyCode::Escape;
        CHECK(shell.key_press(esc_ev, 4.0).kind == UiActionKind::DismissModal);
        const RenderedFrame rf_mod_closed = shell.render_active_frame(9);
        const auto [cmc, smc] = count_prompt_visuals(rf_mod_closed, m_comp);
        CHECK(cmc == 0 && smc == 1);
    }
    {
        auto [s_tree, s_comp] = make_tree(false, true);
        shell.set_panel_tree(0, std::move(s_tree));
        shell.renderer().set_prompt_widget_id(s_comp);
        const RenderedFrame rf_sel = shell.render_active_frame(10);
        const auto [csel, ssel] = count_prompt_visuals(rf_sel, s_comp);
        CHECK(csel == 0 && ssel == 0);
    }
}

void test_r249_standalone_whitespace_reply_dropped_while_continued_preserved() {
    SessionTranscript tx;

    // 1. Standalone whitespace-only AI turn MUST be dropped completely (zero empty Ai entry).
    tx.begin_ai_turn(1);
    tx.append_streaming_ai(1, "   \n\t\r  ");
    tx.finish_ai_turn(1);
    CHECK(tx.committed_entries().empty());

    // 2. Normal reply followed by mid-turn command cut + whitespace-only continuation MUST preserve the continuation spaces!
    tx.begin_ai_turn(2);
    tx.append_streaming_ai(2, "First part");
    tx.append_command_notice("Notice in middle", true);
    tx.append_streaming_ai(2, "   ");
    tx.finish_ai_turn(2);

    const auto& entries = tx.committed_entries();
    CHECK(entries.size() == 3);
    CHECK(entries[0].kind == TranscriptEntryKind::Ai && !entries[0].continues && entries[0].text == "First part");
    CHECK(entries[1].kind == TranscriptEntryKind::Notice);
    CHECK(entries[2].kind == TranscriptEntryKind::Ai && entries[2].continues && entries[2].text == "   ");
}


void test_v1042_hide_mode_peer_talk_show_and_fold() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(shell.hide_mode());
    CHECK(shell.hide_mode_config().peer_talk == PeerTalkMode::Show);

    SessionTranscript& tx = shell.transcript_for_session(77);
    tx.append_person_message("hello");
    tx.begin_ai_turn(1);
    tx.append_streaming_ai(1, "Hi there.");
    tx.finish_ai_turn(1);

    tx.append_bus_message("stella\nCan you check the ring test?", true);
    tx.append_peer_ai("Noted, checking the ring test.");
    tx.append_tool_line("Bash: ctest -R ring", true);
    tx.append_peer_ai("Done with the ring test.");
    tx.append_tool_line("nexus_bus_send: to stella", true);
    tx.append_bus_message("stella\nMerged, thank you.", true);
    tx.begin_ai_turn(2);
    tx.append_streaming_ai(2, "Streaming peer summary.");

    // 1. Stock hide mode (`peer_talk == Show`): peer AI prose (completed + growing) shows; Bus and Tool hide!
    bool growing_vis = false;
    const auto stock_vis = tx.visible_entries(shell.hide_mode_config(), true, true, &growing_vis);
    CHECK(growing_vis);
    auto has_text = [](const std::vector<TranscriptEntry>& list, std::string_view sub) {
        for (const auto& e : list) {
            if (e.text.find(sub) != std::string::npos) return true;
        }
        return false;
    };
    CHECK(has_text(stock_vis, "hello") && has_text(stock_vis, "Hi there."));
    CHECK(has_text(stock_vis, "Noted, checking the ring test.") && has_text(stock_vis, "Done with the ring test."));
    CHECK(has_text(stock_vis, "Streaming peer summary."));
    CHECK(!has_text(stock_vis, "Can you check the ring test?") && !has_text(stock_vis, "Merged, thank you."));
    CHECK(!has_text(stock_vis, "Bash: ctest -R ring") && !has_text(stock_vis, "nexus_bus_send"));

    // 2. Cmd+H toggles hide mode off -> Bus and Tool appear; Cmd+H again restores hide mode!
    KeyEvent cmd_h;
    cmd_h.key = KeyCode::CharH;
    cmd_h.super_or_cmd = true;
    CHECK(shell.key_press(cmd_h, 1.0).kind == UiActionKind::ShortcutToggleHideMode);
    CHECK(!shell.hide_mode());
    const auto shown_all = tx.visible_entries(shell.hide_mode_config(), true, true);
    CHECK(has_text(shown_all, "Can you check the ring test?") && has_text(shown_all, "Bash: ctest -R ring"));
    CHECK(!has_text(shown_all, "nexus_bus_send"));  // hidden_tool_prefixes always hidden

    CHECK(shell.key_press(cmd_h, 1.2).kind == UiActionKind::ShortcutToggleHideMode);
    CHECK(shell.hide_mode());
    const auto rehidden = tx.visible_entries(shell.hide_mode_config(), true, true);
    CHECK(!has_text(rehidden, "Can you check the ring test?") && has_text(rehidden, "Done with the ring test."));

    // 3. Explicit `PeerTalkMode::Fold`: hides all peer entries + growing peer text except ending question once settled!
    HideModeConfig fold_cfg = shell.hide_mode_config();
    fold_cfg.peer_talk = PeerTalkMode::Fold;
    SessionTranscript fold_tx;
    fold_tx.append_person_message("start");
    fold_tx.append_bus_message("stella\nping", true);
    fold_tx.append_peer_ai("Working on it.");
    fold_tx.append_peer_ai("Should I ship this now?");
    bool fold_growing_vis = true;
    const auto while_busy = fold_tx.visible_entries(fold_cfg, true, true, &fold_growing_vis);
    CHECK(!fold_growing_vis);
    CHECK(while_busy.size() == 1 && while_busy[0].text == "start");

    const auto when_idle = fold_tx.visible_entries(fold_cfg, false, false);
    CHECK(when_idle.size() == 2);
    CHECK(when_idle[0].text == "start");
    CHECK(when_idle[1].text == "Should I ship this now?");
}

void test_v1038_out_of_credits_clears_mid_turn_and_step_text_end() {
    // 1. Mid-turn OutOfCredits clears immediately to pulsing blue Knight Rider bar (5f22e58f)
    KnightRiderBar bar;
    bar.set_row_width(600.0f, 1.0f);
    bar.apply_sync_cursor(sync_ns::CursorState::None, 0);
    CHECK(bar.state().look == sync_ns::CursorLook::None);
    bar.apply_sync_cursor(sync_ns::CursorState::Busy, 3);
    CHECK(bar.state().look == sync_ns::CursorLook::Pulse);
    CHECK(bar.state().lamp_count == 3);

    // 2. ACP/Grok step text-end boundary separates consecutive blocks cleanly (7d701c36)
    SessionTranscript tx;
    tx.begin_ai_turn(9);
    tx.append_streaming_ai(9, "Step one finished.");
    tx.end_ai_text_block(9);
    tx.append_streaming_ai(9, "Step two begins.");
    tx.finish_ai_turn(9);
    CHECK(tx.committed_entries().size() == 2);
    CHECK(tx.committed_entries()[0].text == "Step one finished." && !tx.committed_entries()[0].continues);
    CHECK(tx.committed_entries()[1].text == "Step two begins." && !tx.committed_entries()[1].continues);
}

void test_handover_preserves_terminal_bytes_and_session_transcript() {
    WindowShell a(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    TabState ai_tab;
    ai_tab.tab_id = 1;
    ai_tab.session_id = 101;
    ai_tab.group = TabGroup::Ai;
    ai_tab.title = "Emma";
    CHECK(a.open_tab(ai_tab).is_ok());

    TabState term_tab;
    term_tab.tab_id = 2;
    term_tab.session_id = 202;
    term_tab.group = TabGroup::Terminal;
    term_tab.title = "zsh";
    CHECK(a.open_tab(term_tab).is_ok());
    CHECK(a.select_tab(2, 1.0).is_ok());

    // Populate terminal tab with ANSI title, OSC 7 cwd, scrollback lines, active grid bytes, and cursor pos!
    TerminalTabView& term = a.terminal_for_tab(2, 202);
    term.resize(80, 4);
    term.feed_output("\x1b]0;build-shell\x07\x1b]7;file://vision/tmp/emma-v1042-sync\x07");
    term.feed_output("line-0 scrollback\r\nline-1 scrollback\r\nline-2 scrollback\r\n");
    term.feed_output("line-3 grid\r\nline-4 grid\r\nprompt> echo ok");
    term.scroll().set_offset(18.0f);
    const std::size_t expected_total = term.total_lines();
    const std::size_t expected_row = term.cursor_row();
    const std::size_t expected_col = term.cursor_col();
    const std::string expected_last = term.line_text(expected_total - 1);

    // Populate session transcript with committed entries, peer flag, streaming tail, and scroll_y!
    a.set_hide_mode(false);
    SessionTranscript& tx = a.transcript_for_session(101);
    tx.append_person_message("Run tests");
    tx.append_bus_message("stella\nCheck A11", true);
    tx.append_peer_ai("Running A11 tests now.");
    tx.begin_ai_turn(42);
    tx.append_streaming_ai(42, "All green so far");
    tx.set_scroll_y(245.5f);

    auto& draft = a.draft_for_session(101);
    draft.text = "keep this edit";
    draft.caret = 4;
    draft.selection_anchor = 1;
    // A plain draft still emits v5, which carries transcript scroll state.
    const auto old_blob = a.save_handover();
    CHECK(old_blob[4] == 5);
    WindowShell v5(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(v5.restore_handover(old_blob).is_ok());
    CHECK(v5.draft_for_session(101).text == draft.text);
    CHECK(v5.draft_for_session(101).quoted_text_blocks.empty());
    CHECK(std::abs(v5.transcript_for_session(101).scroll_y() - 245.5f) < 0.01f);

    // Text held above the prompt goes over with it, and only then does the blob need v7.
    draft.held_text = "one\n\ntwo";
    const auto held_blob = a.save_handover();
    CHECK(held_blob[4] == 7);
    WindowShell v7(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(v7.restore_handover(held_blob).is_ok());
    CHECK(v7.draft_for_session(101).held_text == "one\n\ntwo" && v7.draft_for_session(101).text == draft.text);
    draft.held_text.clear();

    draft.quoted_text_blocks = {"quoted context"};
    const auto blob = a.save_handover();
    CHECK(blob[4] == 6);

    // Corrupt byte fails CRC without altering target!
    auto corrupt = blob;
    corrupt[corrupt.size() - 8] ^= 0x22u;
    WindowShell b(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(!b.restore_handover(store_ns::ByteSpan(corrupt)).is_ok());
    CHECK(b.find_terminal_for_tab(2) == nullptr);
    CHECK(b.find_transcript_for_session(101) == nullptr);

    // Valid restore into fresh WindowShell preserves exact terminal bytes & transcript entries!
    CHECK(b.restore_handover(store_ns::ByteSpan(blob)).is_ok());
    CHECK(!b.hide_mode());
    const auto& restored_draft = b.draft_for_session(101);
    CHECK(restored_draft.text == "keep this edit");
    CHECK(restored_draft.caret == 4 && restored_draft.selection_anchor == 1);
    CHECK(restored_draft.quoted_text_blocks == std::vector<std::string>{"quoted context"});
    const TerminalTabView* rt = b.find_terminal_for_tab(2);
    CHECK(rt != nullptr);
    CHECK(rt->held_id() == 202);
    CHECK(rt->cols() == 80 && rt->rows() == 4);
    CHECK(rt->title() == "build-shell");
    CHECK(rt->cwd() == "/tmp/emma-v1042-sync");
    CHECK(rt->total_lines() == expected_total);
    CHECK(rt->cursor_row() == expected_row && rt->cursor_col() == expected_col);
    CHECK(rt->line_text(0) == "line-0 scrollback");
    CHECK(rt->line_text(1) == "line-1 scrollback");
    CHECK(rt->line_text(expected_total - 1) == expected_last);
    CHECK(std::abs(rt->scroll().offset() - 18.0f) < 0.01f);

    const SessionTranscript* rtx = b.find_transcript_for_session(101);
    CHECK(rtx != nullptr);
    CHECK(std::abs(rtx->scroll_y() - 245.5f) < 0.01f);
    CHECK(rtx->open_turn_id() == 42);
    CHECK(rtx->streaming_text() == "All green so far");
    const auto rent = rtx->rendered_entries();
    CHECK(rent.size() == 4);
    CHECK(rent[0].kind == TranscriptEntryKind::Person && rent[0].text == "Run tests");
    CHECK(rent[1].kind == TranscriptEntryKind::Bus && rent[1].peer && rent[1].text == "stella\nCheck A11");
    CHECK(rent[2].kind == TranscriptEntryKind::Ai && rent[2].peer && rent[2].text == "Running A11 tests now.");
    CHECK(rent[3].kind == TranscriptEntryKind::Ai && !rent[3].closed && rent[3].text == "All green so far");
}

void test_v1043_out_of_credits_frame1_blue_cursor_and_sibling_recovery() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    TabState t1;
    t1.tab_id = 1;
    t1.session_id = 101;
    t1.group = TabGroup::Ai;
    t1.title = "Emma";
    CHECK(shell.open_tab(t1).is_ok());

    TabState t2;
    t2.tab_id = 2;
    t2.session_id = 102;
    t2.group = TabGroup::Ai;
    t2.title = "Rowan";
    CHECK(shell.open_tab(t2).is_ok());

    const OutOfCreditsStatus out_status{true, 1796090400u, "person@example.test"};
    shell.set_session_credits_out(101, out_status);
    shell.set_session_credits_out(102, out_status);
    shell.cursor_for_session(101).apply_sync_cursor(sync_ns::CursorState::Idle, 0);
    shell.cursor_for_session(102).apply_sync_cursor(sync_ns::CursorState::Idle, 0);

    // At rest while out of credits: grey, as any stop (v1.0.80 withCredits), and the bubble shown on both siblings.
    CHECK(shell.cursor_for_session(101).state().look == sync_ns::CursorLook::Grey);
    CHECK(shell.out_of_credits_for_session(101).has_value());
    CHECK(shell.out_of_credits_for_session(102).has_value());

    {
        // The server's answer: a place to wait for, a refusal, or an answer with no place (another version's, or a
        // command that was no prompt), which nothing would ever end.
        sync_ns::SubmitPromptAck ack;
        ack.request_id = "r";
        ack.enqueue_seq = 5;
        PressedPrompts p;
        for (std::uint64_t id = 1; id <= 3; ++id) p.press(id);
        p.answered({1, true, 0, sync_ns::encode_submit_prompt_ack(ack)});
        p.answered({2, false, 0, {}});
        p.answered({3, true, 0, {}});
        CHECK(p.outgoing() == std::vector<std::uint64_t>{1});
        p.hear(4);
        CHECK(!p.empty());
        p.hear(5);
        CHECK(p.empty());
        // Files on their way: no state ends it, only their arrival, as a command's, or their failure.
        CHECK(!p.sent(6));
        p.press(PressedPrompts::kUnsent);
        p.hear(100);
        CHECK(p.shown(sync_ns::CursorState::Idle) == sync_ns::CursorState::Busy);
        CHECK(p.sent(6) && p.outgoing() == std::vector<std::uint64_t>{6});
        p.drop(6);
        CHECK(p.empty());
    }

    // On the press of a prompt: at work at once, the bubble hidden (the raw credits kept), over any idle heard since.
    auto& pressed = shell.pressed_for_session(101);
    pressed.press(1);
    for (int heard = 0; heard < 2; ++heard) {
        shell.cursor_for_session(101).apply_sync_cursor(pressed.shown(sync_ns::CursorState::Idle), 0);
        CHECK(shell.cursor_for_session(101).state().cursor_state == sync_ns::CursorState::Busy);
        CHECK(shell.cursor_for_session(101).state().look == sync_ns::CursorLook::Pulse);
        CHECK(!shell.out_of_credits_for_session(101).has_value());
        CHECK(shell.raw_credits_for_session(101).has_value());
    }

    // While server runs (Busy or Working; CreditsCheck retired in v1.0.43), cursor pulses blue and bubble stays hidden.
    for (sync_ns::CursorState st : {sync_ns::CursorState::Busy, sync_ns::CursorState::Working}) {
        shell.cursor_for_session(101).apply_sync_cursor(st, 1);
        CHECK(shell.cursor_for_session(101).state().look == sync_ns::CursorLook::Pulse);
        CHECK(!shell.out_of_credits_for_session(101).has_value());
    }

    // If the turn finishes still out of credits, cursor settles to grey and Out-of-credits bubble returns immediately.
    shell.on_ai_turn_finished(101);
    CHECK(shell.cursor_for_session(101).state().look == sync_ns::CursorLook::Grey);
    CHECK(shell.out_of_credits_for_session(101).has_value());

    // Down / Lost while out of credits preserve Red / Outline and keep bubble visible.
    shell.cursor_for_session(101).apply_sync_cursor(sync_ns::CursorState::Down, 0);
    CHECK(shell.cursor_for_session(101).state().look == sync_ns::CursorLook::Red);
    CHECK(shell.out_of_credits_for_session(101).has_value());
    shell.cursor_for_session(101).apply_sync_cursor(sync_ns::CursorState::Lost, 0);
    CHECK(shell.cursor_for_session(101).state().look == sync_ns::CursorLook::Outline);
    CHECK(shell.out_of_credits_for_session(101).has_value());
    shell.cursor_for_session(101).apply_sync_cursor(sync_ns::CursorState::Idle, 0);

    // Sibling recovery: clearing account credits clears BOTH sibling sessions 101 & 102 and settles them to Idle (Grey).
    shell.clear_account_credits("person@example.test");
    CHECK(!shell.out_of_credits_for_session(101).has_value());
    CHECK(!shell.out_of_credits_for_session(102).has_value());
    CHECK(!shell.raw_credits_for_session(101).has_value());
    CHECK(!shell.raw_credits_for_session(102).has_value());
    CHECK(shell.cursor_for_session(101).state().look == sync_ns::CursorLook::Grey);
    CHECK(shell.cursor_for_session(102).state().look == sync_ns::CursorLook::Grey);
}

void test_v1043_hide_mode_zero_shuffle_and_cross_mode_backfill() {
    {
        TranscriptModeLayout previous, next;
        const auto add = [](TranscriptModeLayout& layout, std::uint64_t id, float height) {
            TranscriptLayoutItem item;
            item.entry_id = id;
            item.top = layout.total_height;
            item.bottom = layout.total_height += height;
            layout.items.push_back(item);
        };
        add(previous, 1, 10.0f);
        add(previous, 2, 20.0f);
        add(previous, 3, 20.0f);
        add(previous, 4, 80.0f);
        add(next, 1, 10.0f);
        add(next, 3, 5.0f);
        add(next, 4, 80.0f);
        const auto anchor = [&](float y, bool pinned = false) {
            return SessionTranscript::anchor_scroll_for_hide_toggle(previous, next, y, 10.0f, pinned);
        };
        CHECK(anchor(4.0f) == 4.0f);
        CHECK(anchor(18.0f) == 10.0f);  // Hidden row: start at the next surviving row.
        CHECK(anchor(33.0f) == 13.0f);  // Same row and same intra-row offset.
        CHECK(anchor(39.0f) == 14.0f);  // Shrinking row still contains the anchor.
        CHECK(anchor(52.0f) == 17.0f);
        CHECK(anchor(120.0f, true) == 85.0f);
    }
    for (const bool with_growing : {false, true}) {
        WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
        SessionTranscript& tx = shell.transcript_for_session(88);
        for (int turn = 0; turn < 14; ++turn) {
            const std::string tag = std::to_string(turn);
            tx.append_person_message("Prompt " + tag + ": check sweep pace.");
            tx.begin_ai_turn(static_cast<std::uint64_t>(turn * 2 + 1));
            tx.append_streaming_ai(static_cast<std::uint64_t>(turn * 2 + 1), "StepA " + tag + ": reading.");
            tx.end_ai_text_block(static_cast<std::uint64_t>(turn * 2 + 1));
            tx.append_streaming_ai(static_cast<std::uint64_t>(turn * 2 + 1), "StepB " + tag + ": pace steady.");
            tx.finish_ai_turn(static_cast<std::uint64_t>(turn * 2 + 1));
            tx.append_tool_line("Agent: spawn verifier " + tag, false);
            tx.append_tool_line("SendMessage: verifier " + tag, false);
            tx.begin_ai_turn(static_cast<std::uint64_t>(turn * 2 + 2));
            tx.append_streaming_ai(static_cast<std::uint64_t>(turn * 2 + 2), "StepC " + tag + ": cutoff set.");
            tx.finish_ai_turn(static_cast<std::uint64_t>(turn * 2 + 2));
            tx.append_tool_line("nexus_bus_send: status " + tag, false);
            tx.begin_ai_turn(static_cast<std::uint64_t>(turn * 2 + 100));
            tx.append_streaming_ai(static_cast<std::uint64_t>(turn * 2 + 100), "StepD " + tag + ": done.");
            if (!with_growing || turn < 13) {
                tx.finish_ai_turn(static_cast<std::uint64_t>(turn * 2 + 100));
            }
        }
        if (with_growing) {
            tx.end_ai_text_block(static_cast<std::uint64_t>(13 * 2 + 100));
            tx.append_streaming_ai(static_cast<std::uint64_t>(13 * 2 + 100), "Live streaming follow-up.");
        }

        const TranscriptSpacingStyle spacing{};
        const float col_w = 600.0f;
        const float vp_h = 360.0f;
        const auto measure = [](const TranscriptEntry& e, float) -> float {
            return e.kind == TranscriptEntryKind::Person ? 54.0f : 48.0f;
        };

        auto& cache = shell.transcript_layout_cache(88);
        HideModeConfig cfg_on = shell.hide_mode_config();
        cfg_on.enabled = true;
        HideModeConfig cfg_off = shell.hide_mode_config();
        cfg_off.enabled = false;

        cache.hidden_items = tx.layout_visible_items(cfg_on, col_w, spacing, with_growing, false, measure, nullptr);
        // Simulate unmeasured items in hide_mode=false backfilled from hide_mode=true (bf4c8464).
        cache.items = tx.layout_visible_items(cfg_off, col_w, spacing, with_growing, false, {}, &cache.hidden_items);

        CHECK(cache.hidden_items.items.size() == cache.items.items.size());
        CHECK(cache.hidden_items.items.size() == (with_growing ? (14u * 5u + 1u) : (14u * 5u)));
        CHECK(cache.hidden_items.total_height == cache.items.total_height);

        // Adjacent AI blocks (StepB, StepC, StepD, and live growing tail) keep line_pitch in BOTH modes!
        for (std::size_t i = 0; i < cache.items.items.size(); ++i) {
            const auto& on_it = cache.hidden_items.items[i];
            const auto& off_it = cache.items.items[i];
            CHECK(on_it.continues_reply == off_it.continues_reply);
            CHECK(on_it.gap_above == off_it.gap_above);
            CHECK(on_it.height == off_it.height);
            CHECK(on_it.top == off_it.top);
            CHECK(on_it.bottom == off_it.bottom);
            if (i > 0 && off_it.kind == TranscriptEntryKind::Ai && cache.items.items[i - 1].kind == TranscriptEntryKind::Ai) {
                CHECK(off_it.continues_reply);
                CHECK(std::abs(off_it.gap_above - spacing.line_pitch) < 1e-4f);
            }
        }

        // At foot AND scrolled up: toggling Cmd+H moves 0.00 px!
        float scroll_foot_on = std::max(0.0f, cache.hidden_items.total_height - vp_h);
        float scroll_foot_off = SessionTranscript::anchor_scroll_for_hide_toggle(
            cache.hidden_items, cache.items, scroll_foot_on, vp_h, true);
        CHECK(scroll_foot_off == scroll_foot_on);

        const float mid_scroll = cache.hidden_items.total_height * 0.45f;
        const float mid_after_off = SessionTranscript::anchor_scroll_for_hide_toggle(
            cache.hidden_items, cache.items, mid_scroll, vp_h, false);
        const float mid_after_on = SessionTranscript::anchor_scroll_for_hide_toggle(
            cache.items, cache.hidden_items, mid_after_off, vp_h, false);
        CHECK(mid_after_off == mid_scroll);
        CHECK(mid_after_on == mid_scroll);

        // Live hide_mode_config update clears BOTH items and hidden_items!
        shell.set_hide_mode_config(cfg_off);
        CHECK(shell.transcript_layout_cache(88).items.items.empty());
        CHECK(shell.transcript_layout_cache(88).hidden_items.items.empty());
    }
}

void test_handover_preserves_inflight_terminal_csi_osc() {
    WindowShell a(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    TabState term_tab;
    term_tab.tab_id = 7;
    term_tab.session_id = 707;
    term_tab.group = TabGroup::Terminal;
    term_tab.title = "zsh";
    CHECK(a.open_tab(term_tab).is_ok());

    // 1. Split an OSC 0 title across save_handover -> restore_handover!
    TerminalTabView& term_a = a.terminal_for_tab(7, 707);
    term_a.resize(80, 6);
    term_a.feed_output("\x1b]0;handover-");
    const auto blob_osc = a.save_handover();

    WindowShell b(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(b.restore_handover(store_ns::ByteSpan(blob_osc)).is_ok());
    TerminalTabView& term_b = b.terminal_for_tab(7, 707);
    term_b.feed_output("term\x07");
    CHECK(term_b.title() == "handover-term");

    // 2. Split a CSI SGR color sequence across a second handover!
    term_b.feed_output("\x1b[3");
    const auto blob_csi = b.save_handover();

    WindowShell c(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(c.restore_handover(store_ns::ByteSpan(blob_csi)).is_ok());
    TerminalTabView& term_c = c.terminal_for_tab(7, 707);
    term_c.feed_output("2mOK\x1b[0m");
    CHECK(term_c.line_text(0) == "OK");
    CHECK(term_c.cell_at(0, 0).ch == 'O' && term_c.cell_at(0, 0).fg == 0x4EC96BFFu);
    CHECK(term_c.cell_at(0, 1).ch == 'K' && term_c.cell_at(0, 1).fg == 0x4EC96BFFu);

    // 3. Split right after ESC (\x1b) before OSC 7 cwd sequence!
    term_c.feed_output("\x1b");
    const auto blob_esc = c.save_handover();
    WindowShell d(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(d.restore_handover(store_ns::ByteSpan(blob_esc)).is_ok());
    TerminalTabView& term_d = d.terminal_for_tab(7, 707);
    term_d.feed_output("]7;file://vision/tmp/emma-esc\x07");
    CHECK(term_d.cwd() == "/tmp/emma-esc");
}


void test_v1044_passive_waits_out_of_credits_and_agents_table() {
    store_ns::MemFs memfs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(memfs, "a11_win_v1044", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair ch;
    sync_ns::ServerSync srv(*store, ch.server_side());
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(ch.window_side());
    sync_ns::SessionCursorEngine cur(*store);
    CHECK(cur.open(false).is_ok());
    CHECK(cur.register_session("alpha", 501, true).is_ok());

    auto pump = [&]() {
        for (int i = 0; i < 6; ++i) {
            CHECK(win.tick().is_ok());
            CHECK(srv.tick().is_ok());
            CHECK(win.tick().is_ok());
        }
    };

    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    TabState t1;
    t1.tab_id = 1;
    t1.session_id = 501;
    t1.group = TabGroup::Ai;
    t1.title = "Alpha";
    CHECK(shell.open_tab(t1).is_ok());
    shell.set_session_credits_out(501, OutOfCreditsStatus{false, 1796090400u, "user@example.test"});

    // 1. Passive waits (self-wake + own + ssh) show blue Working & working_agents=1 when credits are available.
    sync_ns::SessionActivityInputs s1;
    s1.session_id = 501;
    s1.ai = "alpha";
    s1.account = "acct-alpha";
    CHECK(cur.set_session_state(s1).is_ok());
    CHECK(cur.schedule_wake({"wk-501", "alpha", "alpha", 0, 0, false, false}).is_ok());
    CHECK(cur.declare_ownership({"own-501", "alpha", 0, "bench", false}).is_ok());
    CHECK(cur.start_ssh_job({"ssh-501", 501, false, false}).is_ok());
    pump();
    shell.sync_from_engine(win, sync_ns::LinkPhase::Connected, 0, 0.016, AnimationPolicy{});
    CHECK(shell.cursor_for_session(501).state().look == sync_ns::CursorLook::Pulse);
    CHECK(shell.tab_strip().find_tab(1)->working_agents == 1u);
    CHECK(!shell.out_of_credits_for_session(501).has_value());

    // 2. Out of credits via CreditsBook yields passive waits to grey + Out-of-credits bubble + tab working_agents=0.
    CHECK(cur.set_account_credits_out("acct-alpha", 1796090400u).is_ok());
    shell.set_session_credits_out(501, OutOfCreditsStatus{true, 1796090400u, "user@example.test"});
    pump();
    shell.sync_from_engine(win, sync_ns::LinkPhase::Connected, 0, 0.016, AnimationPolicy{});
    CHECK(shell.cursor_for_session(501).state().look == sync_ns::CursorLook::Grey);
    CHECK(shell.tab_strip().find_tab(1)->working_agents == 0u);
    CHECK(shell.out_of_credits_for_session(501).has_value());
    CHECK(shell.out_of_credits_for_session(501)->account == "user@example.test");

    // 3. A prompt sent + active turn (`open_turn = true`) pulses blue & hides bubble; turn end returns to bubble
    // even while passive waits (wake/own/ssh) remain!
    shell.press_prompt(501, 1);
    CHECK(shell.cursor_for_session(501).state().look == sync_ns::CursorLook::Pulse);
    CHECK(!shell.out_of_credits_for_session(501).has_value());
    s1.open_turn = true;
    CHECK(cur.set_session_state(s1).is_ok());
    pump();
    shell.pressed_for_session(501).drop(1);     // no server took it in this test: the turn is its own
    shell.sync_from_engine(win, sync_ns::LinkPhase::Connected, 0, 0.016, AnimationPolicy{});
    CHECK(shell.cursor_for_session(501).state().look == sync_ns::CursorLook::Pulse);
    CHECK(!shell.out_of_credits_for_session(501).has_value());

    s1.open_turn = false;
    CHECK(cur.set_session_state(s1).is_ok());
    pump();
    shell.sync_from_engine(win, sync_ns::LinkPhase::Connected, 0, 0.016, AnimationPolicy{});
    CHECK(shell.cursor_for_session(501).state().look == sync_ns::CursorLook::Grey);
    CHECK(shell.tab_strip().find_tab(1)->working_agents == 0u);
    CHECK(shell.out_of_credits_for_session(501).has_value());

    // Window handover v4 preserves OutOfCreditsStatus metadata (`account`, `reset_at`) cleanly.
    const auto win_ho = shell.save_handover();
    WindowShell swapped(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(swapped.restore_handover(store_ns::ByteSpan(win_ho)).is_ok());
    swapped.sync_from_engine(win, sync_ns::LinkPhase::Connected, 0, 0.016, AnimationPolicy{});
    CHECK(swapped.out_of_credits_for_session(501).has_value());
    CHECK(swapped.out_of_credits_for_session(501)->account == "user@example.test");
    CHECK(swapped.out_of_credits_for_session(501)->reset_at == 1796090400u);

    // Clearing credits restores Working (Pulse) on remaining passive waits.
    CHECK(cur.clear_account_credits_out("acct-alpha").is_ok());
    pump();
    swapped.sync_from_engine(win, sync_ns::LinkPhase::Connected, 0, 0.016, AnimationPolicy{});
    CHECK(swapped.cursor_for_session(501).state().look == sync_ns::CursorLook::Pulse);
    CHECK(!swapped.out_of_credits_for_session(501).has_value());

    // 4. v1.0.44 /agents reporting for Muse, Antigravity (>1024 overflow), Claude short names, & empty state.
    CHECK(short_agent_model_name("claude-opus-5-5-20261201[1m]") == "Opus 5.5");
    CHECK(swapped.format_agents_for_session(501) == "No agents at work");

    sync_ns::SessionAgentsRecord agy;
    agy.session_id = 501;
    agy.harness = "antigravity";
    agy.parent_model = "gemini";
    agy.total_agents = 1051u;
    agy.child_count = 1050u;
    for (int i = 0; i < 1050; ++i) {
        agy.children.push_back({"w-" + std::to_string(i), "gemini-4-hydrogen", "high"});
    }
    CHECK(cur.set_session_agents(agy).is_ok());
    pump();
    swapped.sync_from_engine(win, sync_ns::LinkPhase::Connected, 0, 0.016, AnimationPolicy{});
    const std::string agy_tbl = swapped.format_agents_for_session(
        501,
        {{"gemini-4-neon", "high"}, {"gemini-4-carbon", "high"}, {"gemini-4-hydrogen", "high"}},
        {"gemini-4-neon", "gemini-4-carbon", "gemini-4-hydrogen"});
    CHECK(agy_tbl ==
          "| Model | Agents | high | \xE2\x80\x94 |\n"
          "|:--|:-:|:-:|:-:|\n"
          "| gemini-4-hydrogen | 1024 | 1024 |  |\n"
          "| \xE2\x80\x94 | 26 |  | 26 |\n"
          "| gemini-4-neon | 1 | 1 |  |\n"
          "| **Total** | ==**1051**== | **1025** | **26** |");

    sync_ns::SessionAgentsRecord muse;
    muse.session_id = 501;
    muse.harness = "muse";
    muse.total_agents = 101u;
    muse.child_count = 100u;
    for (int i = 0; i < 100; ++i) {
        muse.children.push_back({"m-" + std::to_string(i), "muse-spark-1.3", "medium"});
    }
    CHECK(cur.set_session_agents(muse).is_ok());
    pump();
    swapped.sync_from_engine(win, sync_ns::LinkPhase::Connected, 0, 0.016, AnimationPolicy{});
    const std::string muse_tbl = swapped.format_agents_for_session(
        501, {}, {"muse-wonder-1.0", "muse-spark-1.3"});
    CHECK(muse_tbl ==
          "| Model | Agents | medium | high |\n"
          "|:--|:-:|:-:|:-:|\n"
          "| muse-spark-1.3 | 100 | 100 |  |\n"
          "| muse-wonder-1.0 | 1 |  | 1 |\n"
          "| **Total** | ==**101**== | **100** | **1** |");

    // R243 sealing + /agents command notice renders cleanly in SessionTranscript.
    swapped.transcript_for_session(501).begin_ai_turn(77);
    swapped.transcript_for_session(501).append_streaming_ai(77, "Checking workers...");
    swapped.append_session_command_notice(501, muse_tbl, "muse");
    const auto entries = swapped.transcript_for_session(501).committed_entries();
    CHECK(entries.size() == 2u);
    CHECK(entries[0].kind == TranscriptEntryKind::Ai && entries[0].closed && entries[0].text == "Checking workers...");
    CHECK(entries[1].kind == TranscriptEntryKind::Notice && entries[1].text == muse_tbl);

    srv.stop();
    CHECK(store->close().is_ok());
}

void test_secret_dialog_ai_name_takes_the_shared_ai_name_rule() {
    // The AI half of vault/<ai>/<account> takes the AI name rule (app/common/ai_name.h): names Windows would alter or
    // alias, and ':' (outside the AI name character set), are refused; the account and key keep their own rule.
    for (const char* bad : {"con", "NUL", "aux.txt", "com1", "lpt0", "emma.", "emma ", "emma~1", "em:ma", "-emma",
                            ".emma"}) {
        SecretDialogController dlg;
        CHECK(!dlg.open_user_prompt(1, bad, "default", "KEY").is_ok());
        CHECK(!dlg.is_open());
    }
    for (const char* good : {"emma", "rowan", "console", "com10", "e.mma", "aux-2"}) {
        SecretDialogController dlg;
        CHECK(dlg.open_user_prompt(1, good, "default", "KEY").is_ok());
        CHECK(dlg.is_open());
    }
    {
        // ':' stays allowed in the account and key segments, which are not AI names.
        SecretDialogController dlg;
        CHECK(dlg.open_user_prompt(1, "emma", "acct:1", "KEY:A").is_ok());
    }
}

void test_slash_prompt_history_remains_per_session() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(shell.open_ai_named_session(1, 101, "first", "").is_ok());
    CHECK(shell.open_ai_named_session(2, 202, "second", "").is_ok());
    CHECK(shell.select_tab(1, 0.0).is_ok());
    WidgetTree tree;
    WidgetNode composer;
    composer.kind = WidgetKind::Composer;
    composer.focusable = true;
    const auto id = tree.add_node(std::move(composer));
    shell.set_panel_tree(1, std::move(tree));
    (void)shell.render_active_frame(1);
    shell.renderer().set_focused_widget_id(id);

    auto& transcript = shell.transcript_for_session(101);
    transcript.append_person_message("older");
    const auto position = shell.prompt_history_position(101);
    shell.remember_slash_submission(101, position, "/model");
    shell.remember_slash_submission(101, position, "/model");
    transcript.append_command_notice("different output");
    transcript.append_person_message("newer");
    // A goal's words stand in the conversation alone: Up has what was typed, once.
    {
        WindowShell goals(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
        auto& said = goals.transcript_for_session(101);
        said.append_person_message("win");          // a prompt of the same words, before it
        const auto at = goals.prompt_history_position(101);
        said.append_person_message("win");
        said.append_person_message("next");
        goals.remember_slash_submission(101, at, "/goal win", "win");
        CHECK((goals.prompt_history(101) == std::vector<std::string>{"next", "/goal win", "win"}));
    }
    auto& other = shell.draft_for_session(202);
    other.text = "unsent from second tab";
    other.caret = other.selection_anchor = other.text.size();

    auto& draft = shell.draft_for_session(101);
    double now = 0;
    const auto up = [&] { (void)shell.key_press(KeyEvent{KeyCode::Up}, ++now); };
    up();
    CHECK(draft.text == "newer");
    up();
    CHECK(draft.text == "/model");
    up();
    CHECK(draft.text == "older");

    CHECK(shell.select_tab(2, ++now).is_ok());
    (void)shell.render_active_frame(2);
    shell.renderer().set_focused_widget_id(id);
    up();
    CHECK(other.text == "unsent from second tab");
    CHECK(other.caret == other.text.size());
    CHECK(shell.select_tab(1, ++now).is_ok());
    (void)shell.render_active_frame(3);
    CHECK(draft.text == "older");
}

void test_focused_prompt_history() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(shell.open_ai_named_session(1, 101, "first", "").is_ok());
    CHECK(shell.open_ai_named_session(2, 202, "second", "").is_ok());
    CHECK(shell.select_tab(1, 0.0).is_ok());

    WidgetTree tree;
    WidgetNode composer;
    composer.kind = WidgetKind::Composer;
    composer.focusable = true;
    const auto id = tree.add_node(std::move(composer));
    shell.set_panel_tree(1, std::move(tree));
    (void)shell.render_active_frame(1);
    shell.renderer().set_focused_widget_id(id);

    auto& transcript = shell.transcript_for_session(101);
    transcript.append_person_message("earliest");
    transcript.append_person_message("latest\n🎉");
    transcript.append_command_notice("command result");
    transcript.append_person_message("latest\n🎉");
    transcript.append_bus_message("agent message");
    shell.transcript_for_session(202).append_person_message("other session");

    auto& draft = shell.draft_for_session(101);
    double now = 0;
    const auto key = [&](KeyCode code) { (void)shell.key_press(KeyEvent{code}, ++now); };
    key(KeyCode::Down);
    CHECK(draft.text.empty());
    key(KeyCode::Up);
    CHECK(draft.text == "latest\n🎉");
    CHECK(draft.caret == draft.text.size() && !draft.has_selection());
    key(KeyCode::Up);
    CHECK(draft.text == "earliest");
    key(KeyCode::Up);
    CHECK(draft.text == "earliest");
    key(KeyCode::Down);
    CHECK(draft.text == "latest\n🎉");
    key(KeyCode::Down);
    CHECK(draft.text.empty() && draft.caret == 0 && !draft.has_selection());
    key(KeyCode::Down);
    CHECK(draft.text.empty());

    CHECK(shell.open_tab_menu(1, TabMenuKind::Picker).is_ok());
    key(KeyCode::Up);
    CHECK(draft.text.empty());
    shell.close_tab_menu();
    shell.renderer().set_focused_widget_id(kInvalidNode);
    key(KeyCode::Up);
    CHECK(draft.text.empty());
    shell.renderer().set_focused_widget_id(id);
    draft.quoted_text_blocks.push_back("quote");
    key(KeyCode::Up);
    CHECK(draft.text.empty() && draft.quoted_text_blocks.size() == 1);
    draft.quoted_text_blocks.clear();
    key(KeyCode::Up);
    draft.caret = draft.selection_anchor = 1;
    key(KeyCode::Up);
    CHECK(draft.text == "latest\n🎉");
    draft.text = "edited";
    key(KeyCode::Down);
    CHECK(draft.text == "edited");
    draft = {};
    key(KeyCode::Up);
    key(KeyCode::Escape);
    key(KeyCode::Down);
    CHECK(draft.text == "latest\n🎉");
    draft = {};
    key(KeyCode::Up);
    CHECK(shell.select_tab(2, ++now).is_ok());
    (void)shell.render_active_frame(2);
    shell.renderer().set_focused_widget_id(id);
    key(KeyCode::Up);
    CHECK(shell.draft_for_session(202).text == "other session");
    CHECK(shell.select_tab(1, ++now).is_ok());
    (void)shell.render_active_frame(3);
    shell.renderer().set_focused_widget_id(id);
    key(KeyCode::Down);
    CHECK(draft.text == "latest\n🎉");
}

void test_composer_pointer_selection() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Desktop, 800.0f, 600.0f);
    TabState tab;
    tab.tab_id = 1;
    tab.session_id = 101;
    tab.group = TabGroup::Ai;
    CHECK(shell.open_tab(tab).is_ok());
    tab.tab_id = 2;
    tab.session_id = 202;
    CHECK(shell.open_tab(tab).is_ok());
    CHECK(shell.select_tab(1, 0.0).is_ok());

    WidgetTree tree;
    WidgetNode composer;
    composer.kind = WidgetKind::Composer;
    composer.focusable = true;
    composer.interactive = true;
    composer.style.fixed_h = 48.0f;
    const auto id = tree.add_node(std::move(composer));
    shell.set_panel_tree(0, std::move(tree));
    auto& draft = shell.draft_for_session(101);
    draft.text = "a\xc3\xa9z";
    draft.caret = draft.text.size();
    draft.selection_anchor = draft.caret;

    const auto frame = shell.render_active_frame();
    const Rect box = frame.boxes[id].rect;
    const float x0 = box.x + 8.0f;
    const float adv = 8.0f * shell.responsive_metrics().zoom_k;
    const float y = box.y + 12.0f;

    (void)shell.click(x0 + adv * 1.4f, y, 1.0); // nearer the start of é
    CHECK(draft.caret == 1 && draft.selection_anchor == 1);
    shell.move_prompt_selection(x0 + adv * 1.6f, y, 1.1);
    CHECK(draft.caret == 3 && draft.selection_anchor == 1);
    shell.move_prompt_selection(box.x - 50.0f, y, 1.2);
    CHECK(draft.caret == 0 && draft.selection_anchor == 1);
    shell.move_prompt_selection(box.x + box.w + 50.0f, y, 1.3);
    CHECK(draft.caret == 4 && draft.selection_anchor == 1);

    shell.cancel_prompt_selection();
    shell.move_prompt_selection(x0, y, 1.4);
    CHECK(draft.caret == 4 && draft.selection_anchor == 1);
    (void)shell.click(x0 + adv * 2.0f, y, 1.5, true);
    CHECK(draft.caret == 3 && draft.selection_anchor == 1);
    CHECK(shell.open_tab_menu(1, TabMenuKind::SessionMenu).is_ok());
    shell.move_prompt_selection(x0, y, 1.6);
    CHECK(draft.caret == 3 && draft.selection_anchor == 1);
    shell.close_tab_menu();
    shell.move_prompt_selection(x0, y, 1.7);
    CHECK(draft.caret == 3 && draft.selection_anchor == 1);

    (void)shell.click(x0 + adv * 3.0f, y, 1.8);
    CHECK(draft.caret == 4 && draft.selection_anchor == 4);
    shell.draft_for_session(202).text = "another draft";
    CHECK(shell.select_tab(2, 2.0).is_ok());
    shell.move_prompt_selection(x0, y, 2.1);
    CHECK(draft.caret == 4 && draft.selection_anchor == 4);
    // Its own caret is at its draft's end, where coming to a session puts it: the drag left behind moves neither.
    CHECK(shell.draft_for_session(202).caret == 13 && shell.draft_for_session(202).selection_anchor == 13);
}

void test_composer_visual_wrapping_preserves_draft_offsets() {
    WidgetRenderer renderer;
    WidgetTree tree;
    WidgetNode composer;
    composer.kind = WidgetKind::Composer;
    composer.focusable = true;
    composer.style.padding = 4.0f;
    const auto id = tree.add_node(std::move(composer));
    renderer.set_prompt_widget_id(id);
    ClientLock lock(600.0, false);
    ResponsiveMetrics metrics;
    metrics.content_right = 48.0f; // Five bitmap columns plus padding.
    metrics.content_bottom = 72.0f;
    auto& node = tree.nodes_mut()[id];
    node.text = "ab cd\n\xC3\xA9xyzw!";
    node.caret_offset = 8;
    node.selection_anchor = 8;

    auto render = [&](DrawCmdKind kind) {
        const auto frame = renderer.render_frame(tree, nullptr, 0, lock, metrics);
        std::vector<DrawCmd> commands;
        for (std::size_t i = 0; i < frame.cmd_count; ++i) {
            const auto& cmd = frame.cmds[i];
            if (cmd.kind == kind) {
                commands.push_back(cmd);
            }
        }
        return commands;
    };

    const auto rows = render(DrawCmdKind::PromptText);
    CHECK(rows.size() == 3u);
    CHECK(rows[0].text == "ab cd");
    CHECK(rows[1].text == "\xC3\xA9xyzw");
    CHECK(rows[2].text == "!");
    CHECK(rows[1].rect.y == rows[0].rect.y + 16.0f);

    auto carets = render(DrawCmdKind::PromptCaret);
    CHECK(carets.size() == 1u);
    CHECK(carets[0].rect.x + carets[0].rect.w * 0.5f == rows[1].rect.x + 8.0f);
    CHECK(carets[0].rect.y == rows[1].rect.y);
    CHECK(carets[0].aux_u32 == 8u);

    const PromptLayout layout(node, Rect{0, 0, 48, 72}, 1.0f);
    CHECK(layout.offset_at(11.0f, 21.0f) == 8u);
    CHECK(layout.offset_at(4.0f, 37.0f) == 12u);

    // Preserve selected hard breaks while painting each visual row separately.
    node.selection_anchor = 3;
    const auto marks = render(DrawCmdKind::PromptSelection);
    CHECK(marks.size() == 2u);
    CHECK(marks[0].text == "cd\n");
    CHECK(marks[1].text == "\xC3\xA9");
    CHECK(marks[1].rect.w == 8.0f);
    CHECK(render(DrawCmdKind::PromptCaret).empty());

    node.text = "ab cdef";
    node.caret_offset = 3;
    node.selection_anchor = 3;
    auto soft = render(DrawCmdKind::PromptText);
    CHECK(soft.size() == 2u);
    CHECK(soft[0].text == "ab " && soft[1].text == "cdef");
    carets = render(DrawCmdKind::PromptCaret);
    CHECK(carets.size() == 1u && carets[0].rect.y == soft[1].rect.y);
    CHECK(carets[0].rect.x == soft[1].rect.x);

    metrics.content_right = 72.0f;
    soft = render(DrawCmdKind::PromptText);
    CHECK(soft.size() == 1u && soft[0].text == "ab cdef");
    CHECK(node.text == "ab cdef");

    // Keep the caret visible in a one-row viewport, including the blank row
    // after a pasted CRLF. Scrolling the view must not rewrite the source.
    metrics.content_bottom = 24.0f;
    node.text = "ab\r\n";
    node.selection_anchor = node.caret_offset = node.text.size();
    CHECK(render(DrawCmdKind::PromptText).empty());
    carets = render(DrawCmdKind::PromptCaret);
    CHECK(carets.size() == 1u && carets[0].aux_u32 == 4u);
    CHECK(carets[0].rect.y == 4.0f);
    CHECK(node.text == "ab\r\n");

    // A long paste cannot fill the draw arena with offscreen rows.
    node.text.assign(256 * 1024, 'z');
    node.selection_anchor = node.caret_offset = node.text.size();
    const auto tail = render(DrawCmdKind::PromptText);
    CHECK(tail.size() == 1u);
    CHECK(tail[0].text == "zzzzzzzz");

    node.text.clear();
    node.label = "Message...";
    const PromptLayout placeholder(node, Rect{0, 0, 48, 72}, 1.0f);
    CHECK(placeholder.offset_at(45.0f, 21.0f) == 0u);
}

void test_composer_grapheme_geometry() {
    WidgetRenderer renderer;
    WidgetTree tree;
    WidgetNode composer;
    composer.kind = WidgetKind::Composer;
    composer.focusable = true;
    composer.style.padding = 4.0f;
    composer.text = u8"漢👩‍💻é界";
    composer.caret_offset = 3;
    composer.selection_anchor = 3;
    const auto id = tree.add_node(std::move(composer));
    renderer.set_prompt_widget_id(id);
    ClientLock lock(600.0, false);
    ResponsiveMetrics metrics;
    metrics.content_right = 24.0f; // Two cells plus padding.
    metrics.content_bottom = 40.0f;
    auto& node = tree.nodes_mut()[id];

    auto render = [&](DrawCmdKind kind) {
        const auto frame = renderer.render_frame(tree, nullptr, 0, lock, metrics);
        std::vector<DrawCmd> commands;
        for (std::size_t i = 0; i < frame.cmd_count; ++i) {
            if (frame.cmds[i].kind == kind) commands.push_back(frame.cmds[i]);
        }
        return commands;
    };

    const auto rows = render(DrawCmdKind::PromptText);
    CHECK(rows.size() == 2u);
    CHECK(rows[0].text == u8"漢👩‍💻");
    CHECK(rows[1].text == u8"é界");

    const PromptLayout layout(node, Rect{0, 0, 24, 40}, 1.0f);
    CHECK(layout.offset_at(12.0f, 4.0f) == 3u);
    CHECK(layout.offset_at(20.0f, 4.0f) == 14u);
    CHECK(layout.offset_at(12.0f, 20.0f) == 17u);

    // A legacy insertion inside the combined emoji uses the same boundary as
    // the editor. A wrapped insertion belongs to the beginning of its row.
    node.selection_anchor = node.caret_offset = 7;
    auto carets = render(DrawCmdKind::PromptCaret);
    CHECK(carets.size() == 1u && carets[0].aux_u32 == 3u);
    CHECK(carets[0].rect.x + carets[0].rect.w * 0.5f == rows[0].rect.x + 8.0f);
    node.selection_anchor = node.caret_offset = 14;
    carets = render(DrawCmdKind::PromptCaret);
    CHECK(carets.size() == 1u && carets[0].aux_u32 == 14u);
    CHECK(carets[0].rect.x == rows[1].rect.x);

    node.selection_anchor = 3;
    node.caret_offset = 17;
    const auto marks = render(DrawCmdKind::PromptSelection);
    CHECK(marks.size() == 2u);
    CHECK(marks[0].text == u8"👩‍💻" && marks[0].rect.w == 8.0f);
    CHECK(marks[1].text == u8"é" && marks[1].rect.w == 8.0f);
    CHECK(node.text == u8"漢👩‍💻é界");

    // Both bitmap rasterizers consume one whole cluster per glyph position.
    auto painted = rows[0].text;
    CHECK(take_prompt_bitmap_cell(painted) == 0x6f22u);
    CHECK(painted == u8"👩‍💻");
    CHECK(take_prompt_bitmap_cell(painted) == 0x1f469u && painted.empty());
    painted = rows[1].text;
    CHECK(take_prompt_bitmap_cell(painted) == 'e');
    CHECK(painted == u8"界");
}


void test_logout_question_names_account_and_answers() {
    WindowShell shell({}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    TabState tab;
    tab.tab_id = 41;
    tab.session_id = 101;
    tab.title = "Emma";
    CHECK(shell.open_tab(tab).is_ok());

    unsigned submits = 0;
    std::uint64_t sent_tab = 0;
    std::uint64_t sent_session = 0;
    const auto wire = [&] {
        shell.set_logout_submit_handler([&](std::uint64_t tab_id, std::uint64_t session_id) {
            ++submits;
            sent_tab = tab_id;
            sent_session = session_id;
            return true;
        });
    };
    const auto press = [&](const KeyEvent& event) { return shell.key_press(event, 1.0); };

    // Without a handler or an account there is no question.
    shell.set_logout_submit_handler({});
    CHECK(shell.request_logout_question(41, 101, "acct-one").kind == UiActionKind::None);
    CHECK(!shell.logout_question_open());
    wire();
    CHECK(shell.request_logout_question(41, 101, "").kind == UiActionKind::None);
    CHECK(!shell.logout_question_open());

    CHECK(shell.request_logout_question(41, 101, "acct-one").action_id == "ask_logout_question");
    CHECK(shell.logout_question_open() && shell.logout_question_account() == "acct-one");
    // The prompt behind the question sends nothing for sign-out: the question carries the account, and the draft
    // stays the person's (the engine cleared it when it asked).
    const auto frame = shell.render_active_frame();
    CHECK(frame.cmd_count >= 3);
    CHECK(frame.cmds[frame.cmd_count - 1].kind == DrawCmdKind::TextRun);
    CHECK(frame.cmds[frame.cmd_count - 1].text == "Log out of acct-one?");
    const Rect card = frame.cmds[frame.cmd_count - 1].rect;
    CHECK(shell.click(card.x + 1, card.y + 1, 1.0).kind == UiActionKind::None);
    CHECK(shell.logout_question_open());

    KeyEvent enter{KeyCode::Enter};
    enter.repeated = true;
    CHECK(press(enter).kind == UiActionKind::None);
    CHECK(shell.logout_question_open());
    enter.repeated = false;
    enter.super_or_cmd = true;
    CHECK(press(enter).kind == UiActionKind::None);
    CHECK(shell.logout_question_open() && submits == 0);
    enter.super_or_cmd = false;
    CHECK(press(KeyEvent{KeyCode::Escape}).kind == UiActionKind::DismissModal);
    CHECK(!shell.logout_question_open() && submits == 0);

    CHECK(shell.request_logout_question(41, 101, "acct-one").action_id == "ask_logout_question");
    CHECK(shell.click(0, 0, 1.0).kind == UiActionKind::DismissModal);
    CHECK(!shell.logout_question_open() && submits == 0);

    CHECK(shell.request_logout_question(41, 101, "acct-one").action_id == "ask_logout_question");
    CHECK(press(enter).action_id == "logout_question");
    CHECK(!shell.logout_question_open() && submits == 1 && sent_tab == 41 && sent_session == 101);
    // A second Enter answers nothing twice: the question is gone, and nothing submits again.
    CHECK(press(enter).kind == UiActionKind::None);
    CHECK(submits == 1);

    // The question is the tab's: switching tabs closes it.
    CHECK(shell.request_logout_question(41, 101, "acct-one").action_id == "ask_logout_question");
    TabState other;
    other.tab_id = 42;
    other.session_id = 102;
    CHECK(shell.open_tab(other).is_ok());
    CHECK(shell.select_tab(42, 1.0).is_ok());
    CHECK(!shell.logout_question_open());
    CHECK(shell.select_tab(41, 1.0).is_ok());

    // ... and its conversation's: when the tab no longer shows it, the answer sends nothing.
    CHECK(shell.set_tab_sessions(41, {101, 103}).is_ok());
    shell.set_logout_submit_handler([&](std::uint64_t tab_id, std::uint64_t session_id) {
        const auto* active = shell.tab_strip().active_tab();
        if (active == nullptr || active->tab_id != tab_id || active->session_id != session_id) return false;
        ++submits;
        sent_tab = tab_id;
        sent_session = session_id;
        return true;
    });
    CHECK(shell.request_logout_question(41, 101, "acct-one").action_id == "ask_logout_question");
    CHECK(shell.select_session(41, 103, 1.0).is_ok());
    CHECK(shell.logout_question_open());
    CHECK(press(enter).kind == UiActionKind::None);
    CHECK(!shell.logout_question_open() && submits == 1);
}

void test_command_w_archives_sessions_without_closing_the_ai_tab() {
    WindowShell shell({}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    TabState tab;
    tab.tab_id = 41;
    tab.session_id = 101;
    tab.title = "Emma";
    CHECK(shell.open_tab(tab).is_ok());

    KeyEvent close{KeyCode::CharW};
    close.super_or_cmd = true;
    const auto press = [&](const KeyEvent& event) { return shell.key_press(event, 1.0); };
    CHECK(press(close).kind == UiActionKind::None);
    CHECK(shell.tab_strip().active_tab_id() == 41);

    bool eligible = true;
    bool allow_dispatch = true;
    unsigned sends = 0;
    std::uint64_t sent_session = 0;
    shell.set_session_archive_handlers(
        [&](std::uint64_t tab_id, std::uint64_t requested) -> std::optional<SessionArchiveTarget> {
            CHECK(tab_id == 41);
            if (!eligible) return std::nullopt;
            return SessionArchiveTarget{requested == 0 ? 102 : requested, "Fix CI", false};
        },
        [&](std::uint64_t tab_id, std::uint64_t session_id) {
            CHECK(tab_id == 41);
            ++sends;
            sent_session = session_id;
            return allow_dispatch;
        });

    close.repeated = true;
    CHECK(press(close).kind == UiActionKind::None);
    CHECK(sends == 0);
    close.repeated = false;
    CHECK(press(close).action_id == "archive_session");
    CHECK(sends == 1 && sent_session == 102);
    CHECK(shell.tab_strip().active_tab_id() == 41);

    shell.draft_for_session(102).text = "unfinished";
    CHECK(shell.open_tab_menu(41, TabMenuKind::SessionMenu).is_ok());
    CHECK(press(close).action_id == "ask_archive_session");
    CHECK(shell.active_tab_menu() == TabMenuKind::None);
    CHECK(shell.archive_question_open() && shell.is_prompt_suppressed());
    const auto frame = shell.render_active_frame();
    CHECK(frame.cmd_count >= 3);
    CHECK(frame.cmds[frame.cmd_count - 1].kind == DrawCmdKind::TextRun);
    CHECK(frame.cmds[frame.cmd_count - 1].text == "Archive Fix CI?");
    const Rect card = frame.cmds[frame.cmd_count - 1].rect;
    CHECK(shell.click(card.x + 1, card.y + 1, 1.0).kind == UiActionKind::None);

    KeyEvent enter{KeyCode::Enter};
    enter.repeated = true;
    CHECK(press(enter).kind == UiActionKind::None);
    enter.repeated = false;
    enter.super_or_cmd = true;
    CHECK(press(enter).kind == UiActionKind::None);
    CHECK(shell.archive_question_open() && sends == 1);
    CHECK(press(KeyEvent{KeyCode::Escape}).kind == UiActionKind::DismissModal);
    CHECK(!shell.archive_question_open() && !shell.is_prompt_suppressed());

    CHECK(press(close).action_id == "ask_archive_session");
    CHECK(shell.click(0, 0, 1.0).kind == UiActionKind::DismissModal);
    CHECK(sends == 1);
    CHECK(press(close).action_id == "ask_archive_session");
    eligible = false;
    enter.super_or_cmd = false;
    CHECK(press(enter).kind == UiActionKind::None);
    CHECK(!shell.archive_question_open() && sends == 1);

    eligible = true;
    CHECK(press(close).action_id == "ask_archive_session");
    CHECK(press(enter).action_id == "archive_session");
    CHECK(sends == 2 && sent_session == 102);
    CHECK(shell.draft_for_session(102).text == "unfinished");
    CHECK(shell.tab_strip().active_tab_id() == 41);

    allow_dispatch = false;
    CHECK(press(close).action_id == "ask_archive_session");
    CHECK(press(enter).kind == UiActionKind::None);
    CHECK(sends == 3 && shell.tab_strip().active_tab_id() == 41);
    CHECK(shell.draft_for_session(102).text == "unfinished");
    CHECK(!shell.archive_question_open());

    TabState terminal;
    terminal.tab_id = 42;
    terminal.group = TabGroup::Terminal;
    CHECK(shell.open_tab(terminal).is_ok());
    CHECK(shell.select_tab(41, 1.0).is_ok());
    CHECK(press(close).action_id == "ask_archive_session");
    CHECK(shell.select_tab(42, 1.0).is_ok());
    CHECK(!shell.archive_question_open());
    // A terminal closes by the window's own rules (scripts/views/window_rules.star), never by the hand-drawn key.
    CHECK(press(close).kind == UiActionKind::None);
    CHECK(shell.tab_strip().find_tab(42) != nullptr);

    WindowShell lockable({}, PlatformAuthKind::AppleLocalAuthentication, 10.0, true);
    CHECK(lockable.open_tab(tab).is_ok());
    const auto attempt = lockable.client_lock().prompt();
    CHECK(lockable.client_lock().answer(attempt, LockAnswer::Granted, 1.0));
    lockable.set_session_archive_handlers(
        [](std::uint64_t, std::uint64_t) { return SessionArchiveTarget{101, "Lock test", true}; },
        [&](std::uint64_t, std::uint64_t) { ++sends; return true; });
    CHECK(lockable.key_press(close, 2.0).action_id == "ask_archive_session");
    CHECK(lockable.key_press(enter, 12.0).kind == UiActionKind::BlockedWhileLocked);
    CHECK(sends == 3 && !lockable.archive_question_open());
    // The painter's input finds it idle: the question does not wait behind the lock.
    CHECK(lockable.client_lock().answer(lockable.client_lock().prompt(), LockAnswer::Granted, 20.0));
    CHECK(lockable.key_press(close, 21.0).action_id == "ask_archive_session");
    CHECK(!lockable.header_input(32.0, WindowShell::HeaderInput::Passing));
    CHECK(lockable.client_lock().answer(lockable.client_lock().prompt(), LockAnswer::Granted, 33.0));
    CHECK(!lockable.archive_question_open());
    CHECK(lockable.key_press(enter, 34.0).kind == UiActionKind::None && sends == 3);
}

void test_archive_question_asks_again_when_yes_would_clear() {
    WindowShell shell({}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    TabState tab;
    tab.tab_id = 41;
    tab.session_id = 101;
    tab.title = "Emma";
    CHECK(shell.open_tab(tab).is_ok());
    shell.draft_for_session(102).text = "unfinished";

    int asks = 0;
    bool other_session_closed = false;
    int sends = 0;
    shell.set_session_archive_handlers(
        [&](std::uint64_t tab_id, std::uint64_t) -> std::optional<SessionArchiveTarget> {
            CHECK(tab_id == 41);
            ++asks;
            return SessionArchiveTarget{102, "Fix CI", true, other_session_closed};
        },
        [&](std::uint64_t tab_id, std::uint64_t session_id) {
            CHECK(tab_id == 41 && session_id == 102);
            ++sends;
            return true;
        });

    KeyEvent close{KeyCode::CharW};
    close.super_or_cmd = true;
    CHECK(shell.key_press(close, 1.0).action_id == "ask_archive_session");
    CHECK(shell.archive_question_open());
    auto frame = shell.render_active_frame();
    CHECK(frame.cmd_count >= 1);
    CHECK(frame.cmds[frame.cmd_count - 1].text == "Archive Fix CI?");
    CHECK(asks == 1);

    other_session_closed = true;
    KeyEvent enter{KeyCode::Enter};
    CHECK(shell.key_press(enter, 1.0).action_id == "ask_archive_session");
    CHECK(sends == 0 && shell.archive_question_open());
    frame = shell.render_active_frame();
    CHECK(frame.cmd_count >= 1);
    CHECK(frame.cmds[frame.cmd_count - 1].text == "Clear Fix CI?");

    CHECK(shell.key_press(enter, 1.0).action_id == "archive_session");
    CHECK(sends == 1 && !shell.archive_question_open());
    CHECK(shell.draft_for_session(102).text == "unfinished");
    CHECK(shell.tab_strip().active_tab_id() == 41);
}

void test_command_w_on_the_only_session_and_on_no_session() {
    WindowShell shell({}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    TabState bare;
    bare.tab_id = 7;
    bare.session_id = 0;
    bare.title = "Primary";
    CHECK(shell.open_tab(bare).is_ok());
    KeyEvent close{KeyCode::CharW};
    close.super_or_cmd = true;
    CHECK(shell.key_press(close, 1.0).kind == UiActionKind::None);
    CHECK(shell.tab_strip().find_tab(7) == nullptr);

    TabState tab;
    tab.tab_id = 8;
    tab.session_id = 101;
    tab.title = "Emma";
    CHECK(shell.open_tab(tab).is_ok());
    shell.set_session_archive_handlers(
        [](std::uint64_t, std::uint64_t) {
            return SessionArchiveTarget{101, "Fix CI", true, true};
        },
        [](std::uint64_t, std::uint64_t) { return true; });
    CHECK(shell.key_press(close, 1.0).action_id == "ask_archive_session");
    const auto frame = shell.render_active_frame();
    CHECK(frame.cmd_count >= 1);
    CHECK(frame.cmds[frame.cmd_count - 1].text == "Clear Fix CI?");
}

void test_unnamed_session_asks_with_the_unnamed_word() {
    WindowShell shell({}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    TabState tab;
    tab.tab_id = 41;
    tab.session_id = 101;
    tab.title = "Emma";
    CHECK(shell.open_tab(tab).is_ok());
    bool clear = false;
    shell.set_session_archive_handlers(
        [&](std::uint64_t, std::uint64_t) {
            return SessionArchiveTarget{101, "", true, clear};
        },
        [](std::uint64_t, std::uint64_t) { return true; });
    KeyEvent close{KeyCode::CharW};
    close.super_or_cmd = true;
    CHECK(shell.key_press(close, 1.0).action_id == "ask_archive_session");
    auto frame = shell.render_active_frame();
    CHECK(frame.cmd_count >= 1);
    CHECK(frame.cmds[frame.cmd_count - 1].text == "Archive new session?");

    clear = true;
    KeyEvent enter{KeyCode::Enter};
    CHECK(shell.key_press(enter, 1.0).action_id == "ask_archive_session");
    frame = shell.render_active_frame();
    CHECK(frame.cmd_count >= 1);
    CHECK(frame.cmds[frame.cmd_count - 1].text == "Clear new session?");
}

void test_new_session_shortcut() {
    WindowShell shell({}, PlatformAuthKind::AppleLocalAuthentication, 60.0, false);
    CHECK(shell.open_ai_named_session(1, 101, "Emma", "test").is_ok());
    CHECK(shell.select_tab(1, 0.0).is_ok());
    CHECK(shell.open_tab_menu(1, TabMenuKind::SessionMenu).is_ok());

    KeyEvent event;
    event.key = KeyCode::CharN;
    event.super_or_cmd = true;
    event.repeated = true;
    CHECK(shell.key_press(event, 1.0).kind == UiActionKind::None);
    CHECK(shell.active_tab_menu() == TabMenuKind::SessionMenu);

    event.repeated = false;
    CHECK(shell.key_press(event, 2.0).kind == UiActionKind::ShortcutNewSession);
    CHECK(shell.active_tab_menu() == TabMenuKind::None);
    CHECK(shell.tab_strip().active_tab_id() == 1);

    CHECK(shell.open_tab_menu(1, TabMenuKind::AccountMenu).is_ok());
    CHECK(shell.key_press(event, 3.0).kind == UiActionKind::None);
    CHECK(shell.active_tab_menu() == TabMenuKind::AccountMenu);

    TabState terminal;
    terminal.tab_id = 2;
    terminal.group = TabGroup::Terminal;
    CHECK(shell.open_tab(terminal).is_ok());
    CHECK(shell.select_tab(2, 3.5).is_ok());
    CHECK(shell.key_press(event, 4.0).kind == UiActionKind::None);
}

int main() {
    test_composer_grapheme_geometry();
    test_composer_visual_wrapping_preserves_draft_offsets();
    test_composer_pointer_selection();
    test_focused_prompt_history();
    test_slash_prompt_history_remains_per_session();
    test_logout_question_names_account_and_answers();
    test_command_w_archives_sessions_without_closing_the_ai_tab();
    test_archive_question_asks_again_when_yes_would_clear();
    test_command_w_on_the_only_session_and_on_no_session();
    test_unnamed_session_asks_with_the_unnamed_word();
    test_new_session_shortcut();
    test_session_menu_renders_and_selects_visible_rows();
    test_chrome_tabs_groups_drag_pips_undo_and_responsive();
    test_pending_dash_perimeter_snapping_all_64_steps();
    test_issue_1098_image_quote_rich_copy_and_math();
    test_reply_image_blob_names_session_and_refusal_reaches_slot();
    test_image_header_extents();
    test_reply_image_checked_again();
    test_reply_images_out_of_sight_are_let_go_and_read_again();
    test_workspace_relative_image_fallback();
    test_reply_image_poster_viewport_geometry();
    test_images_are_asked_for_again_on_a_new_link();
    test_inline_math_symbol_anywhere_1206();
    test_transcript_parse_blocks_desktop_port();
    test_viewport_soft_break_joins_desktop_port();
    test_knight_rider_nonfinite_dt_desktop_port();
    test_ordered_list_viewport();
    test_transcript_slot_rich_display_and_search_offsets();
    test_r239_knight_rider_cursor_and_a10_sync();
    test_terminal_kinetic_scroll_and_sound_events();
    test_client_lock_platforms_blanking_and_starlark_refusal();
    test_all_32_widgets_virtual_scroll_modal_and_diagnostic_banner();
    test_window_handover_roundtrip_and_crc_corruption();
    test_r240_r241_secrets_dialog();
    test_secret_dialog_ai_name_takes_the_shared_ai_name_rule();
    test_r242_ai_opened_named_session();
    test_r243_streaming_command_ordering();
    test_a_picker_goes_with_its_session();
    test_a_recalled_prompt_is_kept_over_a_session_switch();
    test_a_handover_after_many_closed_tabs();
    test_a_handover_of_many_prompts();
    test_transcript_follows_and_jumps_per_session();
    test_transcript_sync_tail_distinguishes_sealing_from_growth();
    test_transcript_slot_virtualizes_a_long_reply();
    test_transcript_viewport_anchors_hide_toggle();
    test_logical_selection();
    test_window_drag_and_copy();
    test_transcript_find_input_navigation_and_highlights();
    test_r244_antigravity_usage_reporting();
    test_usage_balance_columns();
    test_r246_knight_rider_two_thirds_cap_badge_above_and_clamp();
    test_focused_composer_edits_one_session();
    test_r248_menu_popup_picker_secret_dialog_suppress_prompt_caret_and_selection();
    test_r249_standalone_whitespace_reply_dropped_while_continued_preserved();
    test_v1042_hide_mode_peer_talk_show_and_fold();
    test_v1038_out_of_credits_clears_mid_turn_and_step_text_end();
    test_handover_preserves_terminal_bytes_and_session_transcript();
    test_v1043_out_of_credits_frame1_blue_cursor_and_sibling_recovery();
    test_v1043_hide_mode_zero_shuffle_and_cross_mode_backfill();
    test_handover_preserves_inflight_terminal_csi_osc();
    test_v1044_passive_waits_out_of_credits_and_agents_table();
    test_client_session_selection_in_one_ai_tab();
    std::printf("app_window_tests: %d checks passed, 0 failed\n", g_checks.load());
    return 0;
}
