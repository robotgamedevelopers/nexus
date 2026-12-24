#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace test = nexus::app::test;

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(static_cast<char>(c)); break;
        }
    }
    return out;
}

std::string make_escaped_delta(std::string_view delta) {
    return std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") +
           json_escape(delta) + R"("}}})";
}

void enqueue_escaped_completion(test::PerSessionMockHost& host,
                                const std::string& seat,
                                std::string_view tail_delta,
                                std::string_view full_answer) {
    host.enqueue_stdout(seat, make_escaped_delta(tail_delta));
    host.enqueue_stdout(
        seat, R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
    host.enqueue_stdout(
        seat, R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
    host.enqueue_stdout(
        seat, std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                  json_escape(full_answer) + R"("})");
}

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName;
    };
    return options;
}

std::size_t count_pending_outbox_rows(store::Store& st) {
    auto tx = st.begin();
    test::require(tx != nullptr, "begin on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

class WindowPeer {
public:
    explicit WindowPeer(const engine::EngineConfig& config) : window_(config) {}

    template <class Channel>
    void open(Channel& channel) {
        test::require(window_.open(&channel).ok(), "open UnifiedWindowEngine peer");
    }

    bool ready() {
        return window_.window_sync() && window_.window_sync()->ready();
    }

    void render_frame() {
        test::require(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                                  "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
                      "render window peer RGBA frame");
    }

    void verify_render_clean() {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        test::require(!frame.arena_overflow && !frame.locked && !frame.content_blanked &&
                          frame.node_count > 0u && frame.cmd_count > 0u,
                      "render_active_frame clean on window peer");
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear: " + std::string(title));
    }

    template <class PumpFn>
    void select(const window::TabState& t, PumpFn&& pump_all) {
        test::require(window_.shell().select_tab(t.tab_id, 0).is_ok(), "select AI tab on window peer");
        pump_all();
        test::require(window_.shell().focused_composer_session() == t.session_id,
                      "selected AI tab composer owns focus on window peer");
    }

    template <class PumpFn>
    void type_multiline_draft(std::uint64_t sid,
                              std::string_view line1,
                              std::string_view line2,
                              PumpFn&& pump_all) {
        ci::Input t1;
        t1.kind = ci::InputKind::text;
        t1.text = std::string(line1);
        window_.route_input(t1);

        ci::Input shift_enter;
        shift_enter.kind = ci::InputKind::key_down;
        shift_enter.key_sym = 13u;
        shift_enter.modifiers = ci::mod::shift;
        window_.route_input(shift_enter);
        pump_all();

        ci::Input t2;
        t2.kind = ci::InputKind::text;
        t2.text = std::string(line2);
        window_.route_input(t2);
        pump_all();

        const std::string expected = std::string(line1) + "\n" + std::string(line2);
        test::require(window_.shell().draft_for_session(sid).text == expected,
                      "multi-line draft preserved verbatim after Shift+Enter");
    }

    template <class PumpFn>
    void submit_current_draft(std::uint64_t sid, PumpFn&& pump_all) {
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13u;
        nexus::app::test::send_with_enter(window_, enter);
        pump_all();
        test::require(window_.shell().draft_for_session(sid).text.empty(),
                      "submitting multi-line draft cleared composer");
    }

    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

    const std::string& draft_text(std::uint64_t sid) {
        return window_.shell().draft_for_session(sid).text;
    }

private:
    engine::UnifiedWindowEngine window_;
    std::uint64_t frame_ = 0;
    std::vector<std::uint8_t> rgba_;
};

void require_entries(const WindowPeer& peer,
                     std::uint64_t sid,
                     const std::vector<std::pair<window::TranscriptEntryKind, std::string>>& expected,
                     const char* context) {
    const auto* view = peer.transcript(sid);
    test::require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    test::require(entries.size() == expected.size(), context);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        test::require(entries[i].kind == expected[i].first &&
                          entries[i].text == expected[i].second &&
                          (entries[i].kind != window::TranscriptEntryKind::Ai || entries[i].closed),
                      context);
    }
}

void test_desktop_two_windows_multiline_composer(const char* repo_root) {
    test::Scratch state("nexus-two-windows-multiline-composer");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const std::string line_a1 = R"(Line A1 "quoted" C:\path\a)";
    const std::string line_a2 = "```cpp\nint a = 1;\n```";
    const std::string draft_a = line_a1 + "\n" + line_a2;
    const std::string escaped_a = json_escape(draft_a);

    const std::string line_b1 = R"(Line B1 {"k":[1,2]})";
    const std::string line_b2 = "Line B2 caf\xC3\xA9 \xF0\x9F\x9A\x80";
    const std::string draft_b = line_b1 + "\n" + line_b2;
    const std::string escaped_b = json_escape(draft_b);

    const std::string turn1_partial = "Reply A line 1\npartial ";
    const std::string turn1_tail = "line 2 settled.";
    const std::string turn1_full = turn1_partial + turn1_tail;

    const std::string turn2_partial = "Reply B line 1\npartial ";
    const std::string turn2_tail = "line 2 completed.";
    const std::string turn2_full = turn2_partial + turn2_tail;

    unsigned sends = 0;
    bool received_a = false;
    bool received_b = false;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(escaped_a) != std::string_view::npos) {
            ++sends;
            received_a = true;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wmc-m1"}}})",
                make_escaped_delta(turn1_partial),
            };
        }
        if (line.find(escaped_b) != std::string_view::npos) {
            ++sends;
            received_b = true;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wmc-m2"}}})",
                make_escaped_delta(turn2_partial),
            };
        }
        return {};
    });

    bus::ManualClock clock(1'700'000'000'000ULL);

    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b799";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    engine::EngineConfig win_a_cfg = server_cfg;
    win_a_cfg.sync_client_id = "window-a";
    win_a_cfg.roster_selection_path = (state.path / "selection-a.bin").string();

    engine::EngineConfig win_b_cfg = server_cfg;
    win_b_cfg.sync_client_id = "window-b";
    win_b_cfg.roster_selection_path = (state.path / "selection-b.bin").string();

    std::uint64_t alpha_id = 0;

    // Phases 1-4 (live dual-window session).
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "start sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(sync::make_submit_prompt_command_handler(
            [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
                if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                    return sync::Status::make(sync::Code::NotFound, "unknown session");
                }
                return sync::Status::ok();
            }));
        test::require(sync_b.start().is_ok(), "start ServerSync for window-b");

        WindowPeer win_a(win_a_cfg);
        WindowPeer win_b(win_b_cfg);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 16) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready(), "both desktop windows synchronized");

        // Phase 1: Both windows view alpha in clean baseline state.
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
                      "both windows resolved the same alpha session_id");
        alpha_id = alpha_a.session_id;
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });
        test::require(win_a.draft_text(alpha_id).empty() && win_b.draft_text(alpha_id).empty(),
                      "Phase 1: both composers start empty");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Type independent multi-line drafts into both windows via Shift+Enter.
        win_a.type_multiline_draft(alpha_id, line_a1, line_a2, [&] { pump_all(); });
        win_b.type_multiline_draft(alpha_id, line_b1, line_b2, [&] { pump_all(); });
        test::require(sends == 0, "Phase 2: Shift+Enter did not submit prompts");
        test::require(win_a.draft_text(alpha_id) == draft_a && win_b.draft_text(alpha_id) == draft_b,
                      "Phase 2: independent multi-line drafts held without cross-contamination");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Submit Window A's multi-line draft; settle Turn 1 on both while Window B's draft stays intact.
        win_a.submit_current_draft(alpha_id, [&] { pump_all(); });
        test::require(sends == 1 && received_a && host.spawned_specs().size() == 1,
                      "Phase 3: exact Window A multi-line prompt reached mock driver");
        test::require(win_b.draft_text(alpha_id) == draft_b,
                      "Phase 3: Window B unsent multi-line draft intact during Turn 1 streaming");

        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (va && vb &&
                test::is_visible_stream_prefix(va->streaming_text(), turn1_partial) &&
                test::is_visible_stream_prefix(vb->streaming_text(), turn1_partial)) {
                break;
            }
        }
        {
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            test::require(va && vb &&
                              test::is_visible_stream_prefix(va->streaming_text(), turn1_partial) &&
                              test::is_visible_stream_prefix(vb->streaming_text(), turn1_partial),
                          "Phase 3: Turn 1 multi-line partial streamed on both windows");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        enqueue_escaped_completion(host, "alpha", turn1_tail, turn1_full);
        pump_all();

        const std::vector<std::pair<window::TranscriptEntryKind, std::string>> after_turn1 = {
            {window::TranscriptEntryKind::Person, draft_a},
            {window::TranscriptEntryKind::Ai, turn1_full},
        };
        require_entries(win_a, alpha_id, after_turn1,
                        "Phase 3: Window A settled Turn 1 preserving exact newlines");
        require_entries(win_b, alpha_id, after_turn1,
                        "Phase 3: Window B settled Turn 1 identically preserving exact newlines");
        test::require(count_pending_outbox_rows(server.store()) == 0,
                      "Phase 3: prompt outbox drained cleanly");
        test::require(win_a.draft_text(alpha_id).empty() && win_b.draft_text(alpha_id) == draft_b,
                      "Phase 3: Window B unsent multi-line draft remained intact after Turn 1 settlement");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 4: Submit Window B's multi-line draft; settle Turn 2 identically on both windows.
        win_b.submit_current_draft(alpha_id, [&] { pump_all(); });
        test::require(sends == 2 && received_b && host.spawned_specs().size() == 1,
                      "Phase 4: exact Window B multi-line prompt reached warm alpha driver");
        test::require(win_a.draft_text(alpha_id).empty() && win_b.draft_text(alpha_id).empty(),
                      "Phase 4: both composers empty after Turn 2 submit");

        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (va && vb &&
                test::is_visible_stream_prefix(va->streaming_text(), turn2_partial) &&
                test::is_visible_stream_prefix(vb->streaming_text(), turn2_partial)) {
                break;
            }
        }
        {
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            test::require(va && vb &&
                              test::is_visible_stream_prefix(va->streaming_text(), turn2_partial) &&
                              test::is_visible_stream_prefix(vb->streaming_text(), turn2_partial),
                          "Phase 4: Turn 2 multi-line partial streamed on both windows");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        enqueue_escaped_completion(host, "alpha", turn2_tail, turn2_full);
        pump_all();

        const std::vector<std::pair<window::TranscriptEntryKind, std::string>> after_turn2 = {
            {window::TranscriptEntryKind::Person, draft_a},
            {window::TranscriptEntryKind::Ai, turn1_full},
            {window::TranscriptEntryKind::Person, draft_b},
            {window::TranscriptEntryKind::Ai, turn2_full},
        };
        require_entries(win_a, alpha_id, after_turn2,
                        "Phase 4: Window A settled all 4 multi-line entries verbatim");
        require_entries(win_b, alpha_id, after_turn2,
                        "Phase 4: Window B settled all 4 multi-line entries identically");
        test::require(count_pending_outbox_rows(server.store()) == 0,
                      "Phase 4: prompt outbox empty after Turn 2");
        test::require(host.spawned_specs().size() == 1,
                      "Phase 4: single warm alpha driver served both multi-line turns");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4 (reopen): Full server + both-window reopen preserves all 4 multi-line entries verbatim with zero replay.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "reopen UnifiedServerEngine");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "restart sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(3);
        sync_b.set_command_handler(sync::make_submit_prompt_command_handler(
            [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
                if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                    return sync::Status::make(sync::Code::NotFound, "unknown session");
                }
                return sync::Status::ok();
            }));
        test::require(sync_b.start().is_ok(), "restart ServerSync for window-b");

        WindowPeer win_a(win_a_cfg);
        WindowPeer win_b(win_b_cfg);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 16) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick Window B ServerSync on reopen");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready(), "reopen: both windows synchronized");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id,
                      "reopen: both windows resolved same alpha session_id");
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });

        const std::vector<std::pair<window::TranscriptEntryKind, std::string>> expected_reopen = {
            {window::TranscriptEntryKind::Person, draft_a},
            {window::TranscriptEntryKind::Ai, turn1_full},
            {window::TranscriptEntryKind::Person, draft_b},
            {window::TranscriptEntryKind::Ai, turn2_full},
        };
        require_entries(win_a, alpha_id, expected_reopen,
                        "reopen: Window A preserved all 4 multi-line entries verbatim");
        require_entries(win_b, alpha_id, expected_reopen,
                        "reopen: Window B preserved all 4 multi-line entries verbatim");
        test::require(win_a.draft_text(alpha_id).empty() && win_b.draft_text(alpha_id).empty(),
                      "reopen: both composers start empty");
        test::require(sends == 2 && host.spawned_specs().size() == 1,
                      "reopen: zero duplicate driver spawns or prompt replay");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: " << argv[0] << " <repo-root>\n";
        return 2;
    }
    try {
        test_desktop_two_windows_multiline_composer(argv[1]);
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
    std::cout << "PASS: app_engine_desktop_two_windows_multiline_composer_test\n";
    return 0;
}
