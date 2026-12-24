#include "fs.h"
#include "window_shell.h"

#include <cstdio>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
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

void pump(sync::ServerSync& srv, sync::WindowSync& win, window::WindowShell& shell, int rounds = 8) {
    window::AnimationPolicy anim;
    for (int i = 0; i < rounds; ++i) {
        (void)win.tick();
        (void)srv.tick();
        (void)win.tick();
        shell.sync_from_engine(win, sync::LinkPhase::Connected, 0u, 0.016, anim);
    }
}

bool transcript_has(const window::WindowShell& shell, std::uint64_t sid, const std::string& needle) {
    const auto* tx = shell.find_transcript_for_session(sid);
    if (!tx) return false;
    for (const auto& e : tx->committed_entries()) {
        if (e.text.find(needle) != std::string::npos) return true;
    }
    return tx->streaming_text().find(needle) != std::string::npos;
}

std::size_t transcript_count_exact(const window::WindowShell& shell, std::uint64_t sid, const std::string& exact) {
    const auto* tx = shell.find_transcript_for_session(sid);
    if (!tx) return 0u;
    std::size_t n = 0u;
    for (const auto& e : tx->committed_entries()) {
        if (e.text == exact) ++n;
    }
    return n;
}

window::TabState make_ai_tab(std::uint64_t tab_id, std::uint64_t sid, std::string title) {
    window::TabState t;
    t.tab_id = tab_id;
    t.session_id = sid;
    t.group = window::TabGroup::Ai;
    t.title = std::move(title);
    return t;
}

// The phone conversation and pad sizes from tests/ios/tests.cmake. Exercise
// the v2 shell's draw commands, without a device, a provider or a transport.
void test_mobile_conversation(window::FormFactor form) {
    const bool phone = form == window::FormFactor::Phone;
    store::MemFs fs;
    std::unique_ptr<store::Store> st;
    CHECK(store::Store::open(fs, "mobile", store::OpenOptions{}, st).is_ok());
    sync::SessionProjectionInput first;
    first.session_id = 11;
    first.session_id_str = "11";
    first.driver_alive = true;
    first.transcript_entries.push_back({1, 1, sync::SyncedTranscriptKind::Ai, true, false, "first reply"});
    CHECK(sync::publish_session_projection(*st, first).is_ok());
    auto second = first;
    second.session_id = 22;
    second.session_id_str = "22";
    second.transcript_entries.clear();
    second.transcript_entries.push_back({1, 1, sync::SyncedTranscriptKind::Person, true, false, "second prompt"});
    CHECK(sync::publish_session_projection(*st, second).is_ok());

    sync::MemoryChannelPair pair;
    sync::ServerSync srv(*st, pair.server_side());
    CHECK(srv.start().is_ok());
    sync::WindowOptions opts;
    opts.client_id = phone ? "phone" : "pad";
    opts.client_epoch = 1;
    sync::WindowSync win(pair.window_side(), opts);
    CHECK(win.send_hello().is_ok());

    window::ChromeConfig chrome;
    chrome.is_ipados = !phone;
    window::WindowShell shell(chrome, window::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    const float width = phone ? 402.0f : 1032.0f;
    const float height = phone ? 874.0f : 1376.0f;
    // What the device says, kept here: the shell's own metrics are held to it, never taken for it.
    window::SafeInsets safe{24, 0, 20, 0};
    float screen_w = width, screen_h = height;
    shell.set_viewport(form, screen_w, screen_h, safe, phone);
    CHECK(shell.open_tab(make_ai_tab(1, 11, "Alpha")).is_ok());
    CHECK(shell.open_tab(make_ai_tab(2, 22, "Beta")).is_ok());
    CHECK(shell.select_tab(2, 0.0).is_ok());
    window::WidgetTree tree;
    window::WidgetNode slot;
    slot.kind = window::WidgetKind::Scroll;
    slot.session_transcript = true;
    (void)tree.add_node(std::move(slot));
    shell.set_panel_tree(0, std::move(tree));
    pump(srv, win, shell);
    CHECK(win.ready());

    // A matching string alone could be offscreen or inside a clipped-out row.
    // Check its box against the safe viewport and every enclosing clip. Keep
    // reporting even clipped matches so negative assertions reject them too.
    // A line's box is its whole column: text wider than its column is not seen here.
    const auto has_text = [&](const window::RenderedFrame& frame, std::string_view text) {
        const auto m = shell.responsive_metrics();
        CHECK(m.viewport_w == screen_w && m.viewport_h == screen_h);
        CHECK(m.safe.top == safe.top && m.safe.left == safe.left);
        CHECK(m.safe.bottom == safe.bottom && m.safe.right == safe.right);
        // Under the phone's back bar or the tablet's strip, and above the home bar.
        CHECK(m.content_top >= safe.top + 44.0f && m.content_bottom <= screen_h - safe.bottom);
        std::vector<window::Rect> clips{{safe.left, safe.top, screen_w - safe.left - safe.right,
                                        screen_h - safe.top - safe.bottom}};
        for (std::size_t i = 0; i < frame.cmd_count; ++i) {
            const auto& cmd = frame.cmds[i];
            if (cmd.kind == window::DrawCmdKind::ClipPush) {
                clips.push_back(cmd.rect);
            } else if (cmd.kind == window::DrawCmdKind::ClipPop) {
                CHECK(clips.size() > 1);
                if (clips.size() > 1) clips.pop_back();
            } else if (cmd.text == text) {
                const auto& r = cmd.rect;
                CHECK(r.w > 0 && r.h > 0);
                for (const auto& clip : clips) {
                    CHECK(r.x >= clip.x && r.x + r.w <= clip.x + clip.w);
                    CHECK(r.y >= clip.y && r.y + r.h <= clip.y + clip.h);
                }
                return true;
            }
        }
        return false;
    };
    const auto portrait = shell.render_active_frame(0, &win, {}, true);
    CHECK(has_text(portrait, "second prompt"));
    CHECK(!has_text(portrait, "first reply"));
    CHECK(has_text(portrait, "Alpha") == !phone);
    CHECK(has_text(portrait, "Beta") == !phone);

    // A reply delivered during rotation stays with its own conversation.
    safe = {0, 32, 16, 32};
    std::swap(screen_w, screen_h);
    shell.set_viewport(form, screen_w, screen_h, safe, phone);
    second.transcript_entries.push_back({2, 1, sync::SyncedTranscriptKind::Ai, true, false, "second reply"});
    CHECK(sync::publish_session_projection(*st, second).is_ok());
    pump(srv, win, shell);
    CHECK(shell.tab_strip().active_tab_id() == 2);
    const auto landscape = shell.render_active_frame(1, &win, {}, true);
    CHECK(has_text(landscape, "second prompt"));
    CHECK(has_text(landscape, "second reply"));
    CHECK(!has_text(landscape, "first reply"));
    CHECK(has_text(landscape, "Beta") == !phone);
    CHECK(shell.select_tab(1, 0.0).is_ok());
    const auto other = shell.render_active_frame(2, &win, {}, true);
    CHECK(has_text(other, "first reply"));
    CHECK(!has_text(other, "second prompt"));
    CHECK(!has_text(other, "second reply"));
}

// 1. Multi-tab prompt submission + durable outbox drain + transcript/status projection (sid=1,2,3)
// 2. Link drop mid-turn + reconnect snapshot recovery + CommandAck loss dedup (no silent replay)
void test_multitab_prompts_and_link_drop_dedup() {
    store::MemFs fs;
    std::unique_ptr<store::Store> st;
    CHECK(store::Store::open(fs, "win_int_multitab", store::OpenOptions{}, st).is_ok());

    const std::set<std::string> allowed_sids = {"1", "2", "3"};
    std::map<std::string, sync::SessionProjectionInput> sessions;
    for (std::uint64_t sid = 1u; sid <= 3u; ++sid) {
        sync::SessionProjectionInput p;
        p.session_id = sid;
        p.session_id_str = std::to_string(sid);
        p.driver_alive = true;
        sessions[p.session_id_str] = p;
    }

    sync::MemoryChannelPair pair;
    sync::ServerSync srv(*st, pair.server_side());
    srv.set_command_handler(sync::make_submit_prompt_command_handler(
        [&](const sync::SyncCommand& cmd, const sync::SubmitPromptRequest& req, store::Transaction&) -> sync::Status {
            if (cmd.client_id != "win-main") return sync::Status::make(sync::Code::Refused, "unauthorized");
            if (allowed_sids.find(req.session_id) == allowed_sids.end()) {
                return sync::Status::make(sync::Code::NotFound, "unknown session");
            }
            return sync::Status::ok();
        }));
    CHECK(srv.start().is_ok());

    sync::WindowOptions wopts;
    wopts.client_id = "win-main";
    wopts.client_epoch = 10u;
    sync::WindowSync win(pair.window_side(), wopts);
    CHECK(win.send_hello().is_ok());

    window::WindowShell shell(window::ChromeConfig{}, window::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    window::TabState dash;
    dash.tab_id = 100u;
    dash.group = window::TabGroup::Dashboard;
    dash.title = "Dashboard";
    CHECK(shell.open_tab(dash).is_ok());
    CHECK(shell.open_tab(make_ai_tab(1u, 1u, "alpha")).is_ok());
    CHECK(shell.open_tab(make_ai_tab(2u, 2u, "beta")).is_ok());
    CHECK(shell.open_tab(make_ai_tab(3u, 3u, "gamma")).is_ok());
    CHECK(shell.select_tab(2u, 0.0).is_ok());
    pump(srv, win, shell);
    CHECK(win.ready());

    // Submit prompts to sid=1, sid=2, and an invalid sid=99.
    std::uint64_t seq1 = 0, seq2 = 0, seq99 = 0;
    CHECK(win.send_command(sync::kCmdSessionSubmitPrompt, sync::encode_submit_prompt_payload({"1", "ask alpha"}), &seq1).is_ok());
    CHECK(win.send_command(sync::kCmdSessionSubmitPrompt, sync::encode_submit_prompt_payload({"2", "ask beta"}), &seq2).is_ok());
    CHECK(win.send_command(sync::kCmdSessionSubmitPrompt, sync::encode_submit_prompt_payload({"99", "bad sid"}), &seq99).is_ok());
    pump(srv, win, shell);

    const auto acks = win.take_command_results();
    CHECK(acks.size() == 3u);
    CHECK(acks[0].cmd_seq == seq1 && acks[0].accepted);
    CHECK(acks[1].cmd_seq == seq2 && acks[1].accepted);
    CHECK(acks[2].cmd_seq == seq99 && !acks[2].accepted && acks[2].code == static_cast<std::uint32_t>(sync::Code::NotFound));
    CHECK(win.list(sync::kKindPromptOutbox).empty());

    // Drain outbox -> simulate replies on sid=1 and sid=2 -> project both.
    std::map<std::string, std::size_t> dispatch_counts;
    std::size_t drained = 0;
    CHECK(sync::drain_prompt_outbox(
              *st,
              [&](const sync::PromptOutboxRecord& rec) -> sync::PromptDispatchOutcome {
                  ++dispatch_counts[rec.session_id];
                  auto& p = sessions[rec.session_id];
                  const std::uint64_t turn = dispatch_counts[rec.session_id];
                  p.transcript_entries.push_back(sync::SyncedTranscriptEntry{
                      p.transcript_entries.size() + 1u, turn, sync::SyncedTranscriptKind::Person, true, false, rec.prompt});
                  p.transcript_entries.push_back(sync::SyncedTranscriptEntry{
                      p.transcript_entries.size() + 1u, turn, sync::SyncedTranscriptKind::Ai, true, false,
                      "reply-" + rec.session_id + "-" + std::to_string(turn)});
                  p.open_turn_id = 0u;
                  return sync::PromptDispatchOutcome{true, turn, "", ""};
              },
              [&](const sync::PromptOutboxRecord& rec, const sync::PromptDispatchOutcome&) -> store::Status {
                  return sync::publish_session_projection(*st, sessions[rec.session_id]);
              },
              &drained)
              .is_ok());
    CHECK(drained == 2u);
    CHECK(dispatch_counts["1"] == 1u && dispatch_counts["2"] == 1u && dispatch_counts["3"] == 0u);

    pump(srv, win, shell);
    CHECK(transcript_has(shell, 1u, "ask alpha") && transcript_has(shell, 1u, "reply-1-1"));
    CHECK(transcript_has(shell, 2u, "ask beta") && transcript_has(shell, 2u, "reply-2-1"));
    CHECK(shell.find_transcript_for_session(3u) == nullptr);
    CHECK(shell.tab_strip().active_tab_id() == 2u);

    // Link drop before CommandAck on sid=2 + reconnect + forced snapshot resync -> ZERO replay/duplicates!
    std::uint64_t seq_drop = 0;
    CHECK(win.send_command(sync::kCmdSessionSubmitPrompt, sync::encode_submit_prompt_payload({"2", "once-across-drop"}), &seq_drop).is_ok());
    (void)srv.tick();                          // Server executes & enqueues outbox + sends CommandAck
    pair.drop_channel_queues(sync::kChannelCmd);  // Drop CommandAck in flight!
    win.on_link_reconnected();
    pump(srv, win, shell);

    const auto acks_drop = win.take_command_results();
    CHECK(acks_drop.size() == 1u && acks_drop[0].cmd_seq == seq_drop && acks_drop[0].accepted);
    CHECK(srv.deduped_cmds() >= 1u);

    drained = 0;
    CHECK(sync::drain_prompt_outbox(
              *st,
              [&](const sync::PromptOutboxRecord& rec) -> sync::PromptDispatchOutcome {
                  ++dispatch_counts[rec.session_id];
                  auto& p = sessions[rec.session_id];
                  const std::uint64_t turn = dispatch_counts[rec.session_id];
                  p.transcript_entries.push_back(sync::SyncedTranscriptEntry{
                      p.transcript_entries.size() + 1u, turn, sync::SyncedTranscriptKind::Person, true, false, rec.prompt});
                  p.open_turn_id = turn;
                  return sync::PromptDispatchOutcome{true, turn, "", ""};
              },
              [&](const sync::PromptOutboxRecord& rec, const sync::PromptDispatchOutcome&) -> store::Status {
                  return sync::publish_session_projection(*st, sessions[rec.session_id]);
              },
              &drained)
              .is_ok());
    CHECK(drained == 1u && dispatch_counts["2"] == 2u);

    // Force a full snapshot resync + 10x repeated sync_from_engine cycles -> active tab & transcript counts invariant.
    CHECK(win.send_hello(/*force_resync=*/true).is_ok());
    pump(srv, win, shell, 12);
    CHECK(shell.tab_strip().active_tab_id() == 2u);
    CHECK(transcript_count_exact(shell, 2u, "ask beta") == 1u);
    CHECK(transcript_count_exact(shell, 2u, "once-across-drop") == 1u);
    CHECK(shell.find_transcript_for_session(2u)->open_turn_id() == 2u);
}

// 3. Crash-before/after-call recovery + terminal error + uncertain_dispatch + recovery across tab switches
void test_crash_recovery_uncertain_and_tab_switches() {
    store::MemFs fs;
    std::unique_ptr<store::Store> st;
    CHECK(store::Store::open(fs, "win_int_crash", store::OpenOptions{}, st).is_ok());

    // Enqueue sid=1 (will be claimed -> Dispatching before crash) and sid=3 (Queued before crash).
    std::string req1, req3;
    CHECK(st->transact([&](store::Transaction& tx) -> store::Status {
        sync::SyncCommand c1{"win-old", 1u, sync::kCmdSessionSubmitPrompt, {}, 5u};
        store::Status s1 = sync::enqueue_prompt_in_tx(tx, c1, {"1", "maybe-sent"}, req1);
        if (!s1.is_ok()) return s1;
        sync::SyncCommand c3{"win-old", 2u, sync::kCmdSessionSubmitPrompt, {}, 5u};
        return sync::enqueue_prompt_in_tx(tx, c3, {"3", "definitely-queued"}, req3);
    }).is_ok());

    std::optional<sync::PromptOutboxRecord> claimed;
    CHECK(sync::claim_next_queued_prompt(*st, claimed).is_ok());
    CHECK(claimed.has_value() && claimed->request_id == req1 && claimed->state == sync::PromptOutboxState::Dispatching);

    // Simulate server crash & reopen on same MemFs.
    st.reset();
    CHECK(store::Store::open(fs, "win_int_crash", store::OpenOptions{}, st).is_ok());

    // Recover uncertain Dispatching row (sid=1) BEFORE draining Queued row (sid=3).
    std::size_t uncertain_cnt = 0;
    CHECK(sync::recover_prompt_outbox(
              *st,
              [&](const sync::PromptOutboxRecord& rec) -> store::Status {
                  sync::SessionProjectionInput p;
                  p.session_id = 1u;
                  p.session_id_str = rec.session_id;
                  p.driver_alive = true;
                  p.uncertain_dispatch = true;
                  p.uncertain_request_id = rec.request_id;
                  p.last_turn_errored = true;
                  p.last_error_code = "dispatch_uncertain";
                  p.last_error_message = "interrupted by restart; not replayed";
                  return sync::publish_session_projection(*st, p);
              },
              &uncertain_cnt)
              .is_ok());
    CHECK(uncertain_cnt == 1u);

    std::vector<std::string> dispatched_sids;
    std::size_t drained = 0;
    CHECK(sync::drain_prompt_outbox(
              *st,
              [&](const sync::PromptOutboxRecord& rec) -> sync::PromptDispatchOutcome {
                  dispatched_sids.push_back(rec.session_id);
                  return sync::PromptDispatchOutcome{true, 1u, "", ""};
              },
              [&](const sync::PromptOutboxRecord& rec, const sync::PromptDispatchOutcome& out) -> store::Status {
                  sync::SessionProjectionInput p;
                  p.session_id = 3u;
                  p.session_id_str = rec.session_id;
                  p.driver_alive = true;
                  p.open_turn_id = out.turn_id;
                  p.transcript_entries.push_back(sync::SyncedTranscriptEntry{
                      1u, out.turn_id, sync::SyncedTranscriptKind::Person, true, false, rec.prompt});
                  return sync::publish_session_projection(*st, p);
              },
              &drained)
              .is_ok());
    CHECK(drained == 1u && dispatched_sids.size() == 1u && dispatched_sids[0] == "3");

    // Reconnect a window and verify both sid=1 (uncertain, never replayed) and sid=3 (dispatched).
    sync::MemoryChannelPair pair;
    sync::ServerSync srv(*st, pair.server_side());
    CHECK(srv.start().is_ok());
    sync::WindowSync win(pair.window_side(), sync::WindowOptions{"win-reborn", 6u});
    CHECK(win.send_hello().is_ok());

    window::WindowShell shell(window::ChromeConfig{}, window::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(shell.open_tab(make_ai_tab(1u, 1u, "alpha")).is_ok());
    CHECK(shell.open_tab(make_ai_tab(3u, 3u, "gamma")).is_ok());
    CHECK(shell.select_tab(1u, 0.0).is_ok());
    pump(srv, win, shell);

    const auto* st1 = shell.session_status_for(1u);
    CHECK(st1 != nullptr && st1->uncertain_dispatch && st1->has_terminal_error && st1->uncertain_request_id == req1);
    CHECK(transcript_has(shell, 3u, "definitely-queued"));
    CHECK(!transcript_has(shell, 1u, "maybe-sent"));

    // Switch tabs 1 -> 3 -> 1 and then recover sid=1 on next healthy turn.
    CHECK(shell.select_tab(3u, 1.0).is_ok());
    CHECK(shell.select_tab(1u, 2.0).is_ok());
    CHECK(shell.session_status_for(1u) != nullptr && shell.session_status_for(1u)->uncertain_dispatch);

    sync::SessionProjectionInput recovered;
    recovered.session_id = 1u;
    recovered.driver_alive = true;
    recovered.transcript_entries.push_back(sync::SyncedTranscriptEntry{1u, 2u, sync::SyncedTranscriptKind::Person, true, false, "fresh turn"});
    recovered.transcript_entries.push_back(sync::SyncedTranscriptEntry{2u, 2u, sync::SyncedTranscriptKind::Ai, true, false, "all clear"});
    CHECK(sync::publish_session_projection(*st, recovered).is_ok());
    pump(srv, win, shell);

    const auto* st1_after = shell.session_status_for(1u);
    CHECK(st1_after != nullptr && !st1_after->uncertain_dispatch && !st1_after->has_terminal_error && st1_after->driver_alive);
    CHECK(transcript_has(shell, 1u, "fresh turn") && transcript_has(shell, 1u, "all clear"));
}

// 4. All 5 replicated kinds (cursor + meter + agents + transcript + status) in one sync_from_engine cycle
void test_all_five_replicated_kinds_in_one_cycle() {
    store::MemFs fs;
    std::unique_ptr<store::Store> st;
    CHECK(store::Store::open(fs, "win_int_five_kinds", store::OpenOptions{}, st).is_ok());

    sync::SessionCursorEngine cursor_eng(*st);
    CHECK(cursor_eng.open().is_ok());
    CHECK(cursor_eng.register_session("alpha", 1u, true).is_ok());

    sync::SessionActivityInputs act;
    act.session_id = 1u;
    act.ai = "alpha";
    act.open_turn = true;
    act.child_agents = 2u;
    CHECK(cursor_eng.set_session_state(act).is_ok());

    sync::SessionMeter meter;
    meter.session_id = 1u;
    meter.harness = "antigravity";
    meter.model = "gemini-4-carbon";
    meter.context_used = 12000u;
    meter.context_size = 200000u;
    meter.input_tokens = 9000u;
    meter.output_tokens = 3000u;
    CHECK(cursor_eng.set_session_meter(meter).is_ok());

    sync::SessionAgentsRecord agents;
    agents.session_id = 1u;
    agents.harness = "antigravity";
    agents.parent_model = "gemini-4-carbon";
    agents.parent_effort = "high";
    agents.total_agents = 3u;
    agents.child_count = 2u;
    agents.children.push_back(sync::ChildAgentRun{"worker-1", "gemini-4-carbon", "high"});
    agents.children.push_back(sync::ChildAgentRun{"worker-2", "gemini-4-carbon", "high"});
    CHECK(cursor_eng.set_session_agents(agents).is_ok());

    sync::SessionProjectionInput proj;
    proj.session_id = 1u;
    proj.open_turn_id = 1u;
    proj.driver_alive = true;
    proj.transcript_entries.push_back(sync::SyncedTranscriptEntry{1u, 1u, sync::SyncedTranscriptKind::Person, true, false, "run tests"});
    proj.transcript_entries.push_back(sync::SyncedTranscriptEntry{2u, 1u, sync::SyncedTranscriptKind::CommandNotice, true, false, "/agents"});
    proj.growing_text = "running in parallel...";
    proj.growing_continuing = true;
    CHECK(sync::publish_session_projection(*st, proj).is_ok());

    sync::MemoryChannelPair pair;
    sync::ServerSync srv(*st, pair.server_side());
    CHECK(srv.start().is_ok());
    sync::WindowSync win(pair.window_side(), sync::WindowOptions{"win-five", 1u});
    CHECK(win.send_hello().is_ok());

    window::WindowShell shell(window::ChromeConfig{}, window::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(shell.open_tab(make_ai_tab(1u, 1u, "alpha")).is_ok());
    pump(srv, win, shell);

    // 1) Cursor / KnightRiderBar
    CHECK(shell.cursor_for_session(1u).state().look == sync::CursorLook::Pulse);
    CHECK(shell.cursor_for_session(1u).state().lamp_count == 3u);
    CHECK(shell.tab_strip().find_tab(1u)->working_agents == 3u);
    // 2) Meter
    const auto* wm = shell.meter_for_session(1u);
    CHECK(wm != nullptr && wm->context_used == 12000u && wm->output_tokens == 3000u);
    // 3) Agents
    const auto* wa = shell.agents_for_session(1u);
    CHECK(wa != nullptr && wa->child_count == 2u && wa->children.size() == 2u);
    // 4) Transcript (committed + streaming growing_text)
    const auto* wt = shell.find_transcript_for_session(1u);
    CHECK(wt != nullptr && wt->open_turn_id() == 1u);
    CHECK(transcript_has(shell, 1u, "run tests"));
    CHECK(transcript_has(shell, 1u, "/agents"));
    CHECK(wt->streaming_text() == "running in parallel...");
    // 5) Status
    const auto* ws = shell.session_status_for(1u);
    CHECK(ws != nullptr && ws->driver_alive && ws->open_turn_id == 1u && !ws->has_terminal_error);

    // Finish turn & seal streaming text -> cursor returns to Grey/Idle, transcript sealed, status open_turn_id == 0.
    act.open_turn = false;
    act.child_agents = 0u;
    CHECK(cursor_eng.set_session_state(act).is_ok());
    proj.open_turn_id = 0u;
    proj.transcript_entries.push_back(sync::SyncedTranscriptEntry{3u, 1u, sync::SyncedTranscriptKind::Ai, true, true, "all tests green"});
    proj.growing_text.clear();
    proj.growing_continuing = false;
    CHECK(sync::publish_session_projection(*st, proj).is_ok());
    pump(srv, win, shell);

    CHECK(shell.cursor_for_session(1u).state().look == sync::CursorLook::Grey);
    CHECK(shell.find_transcript_for_session(1u)->open_turn_id() == 0u);
    CHECK(transcript_has(shell, 1u, "all tests green"));
    CHECK(shell.session_status_for(1u)->open_turn_id == 0u);
}

}  // namespace

int main() {
    test_mobile_conversation(window::FormFactor::Phone);
    test_mobile_conversation(window::FormFactor::Tablet);
    test_multitab_prompts_and_link_drop_dedup();
    test_crash_recovery_uncertain_and_tab_switches();
    test_all_five_replicated_kinds_in_one_cycle();
    if (g_failed != 0) {
        std::fprintf(stderr, "app_window_sync_integration_test: %d/%d FAILED\n", g_failed, g_checks);
        return 1;
    }
    std::printf("app_window_sync_integration_test: %d/%d passed\n", g_checks, g_checks);
    return 0;
}
