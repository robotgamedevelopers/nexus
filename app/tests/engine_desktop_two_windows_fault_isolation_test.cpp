#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace test = nexus::app::test;

constexpr char kAlphaPrompt1[] = "Alpha Turn 1 from window-a before crash.";
constexpr char kAlphaPartial1[] = "Alpha Turn 1 partial ";

constexpr char kAlphaPrompt2[] = "Alpha Turn 2 recovery from window-a.";
constexpr char kAlphaPartial2[] = "Alpha recovery partial ";
constexpr char kAlphaTail2[] = "settled cleanly.";
constexpr char kAlphaFull2[] = "Alpha recovery partial settled cleanly.";

constexpr char kBetaPrompt1[] = "Beta Turn 1 from window-b unaffected by alpha crash.";
constexpr char kBetaPartial1[] = "Beta Turn 1 partial ";
constexpr char kBetaTail1[] = "completed uninterrupted.";
constexpr char kBetaFull1[] = "Beta Turn 1 partial completed uninterrupted.";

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

sync::ServerSync::CommandHandler make_submit_handler() {
    return sync::make_submit_prompt_command_handler(
        [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
            if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                return sync::Status::make(sync::Code::NotFound, "unknown session");
            }
            return sync::Status::ok();
        });
}

struct TranscriptSnapshot {
    window::TranscriptEntryKind kind;
    bool closed = false;
    std::string text;
};

std::vector<TranscriptSnapshot> snapshot_transcript(const window::SessionTranscript* tx) {
    test::require(tx != nullptr && tx->streaming_text().empty(), "settled transcript exists");
    std::vector<TranscriptSnapshot> out;
    out.reserve(tx->committed_entries().size());
    for (const auto& entry : tx->committed_entries()) {
        out.push_back(TranscriptSnapshot{entry.kind, entry.closed, entry.text});
    }
    return out;
}

bool transcripts_equal(const std::vector<TranscriptSnapshot>& a, const std::vector<TranscriptSnapshot>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].kind != b[i].kind || a[i].closed != b[i].closed || a[i].text != b[i].text) {
            return false;
        }
    }
    return true;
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
    void type_and_submit(const window::TabState& t, std::string_view prompt, PumpFn&& pump_all) {
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        test::require(window_.shell().draft_for_session(t.session_id).text == prompt,
                      "typed text reached window peer draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13u;
        nexus::app::test::send_with_enter(window_, enter);
        pump_all();
        test::require(window_.shell().draft_for_session(t.session_id).text.empty(),
                      "accepted command cleared draft on window peer");
    }

    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

    sync::CursorLook cursor_look(std::uint64_t sid) {
        return window_.shell().cursor_for_session(sid).state().look;
    }

    const sync::SessionStatusRecord* session_status(std::uint64_t sid) const {
        return window_.shell().session_status_for(sid);
    }

    std::optional<window::SessionStatusBanner> status_banner(std::uint64_t sid) const {
        return window_.shell().session_status_banner_for(sid);
    }

private:
    engine::UnifiedWindowEngine window_;
    std::uint64_t frame_ = 0;
    std::vector<std::uint8_t> rgba_;
};

void test_desktop_two_windows_fault_isolation(const char* repo_root) {
    test::Scratch state("nexus-two-windows-fault-isolation");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[
            {"name":"alpha","accounts":["fixture"],"admin":true},
            {"name":"beta","accounts":["fixture"],"admin":true}
        ]})");

    unsigned alpha_sends = 0;
    unsigned beta_sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kAlphaPrompt1) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wfi-a1"}}})",
                test::make_text_delta(kAlphaPartial1),
            };
        }
        if (seat == "alpha" && line.find(kAlphaPrompt2) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wfi-a2"}}})",
                test::make_text_delta(kAlphaPartial2),
            };
        }
        if (seat == "beta" && line.find(kBetaPrompt1) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wfi-b1"}}})",
                test::make_text_delta(kBetaPartial1),
            };
        }
        return {};
    });

    bus::ManualClock clock(1'700'000'000'000ULL);

    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8cc";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    engine::EngineConfig cfg_a = server_cfg;
    cfg_a.sync_client_id = "window-a";
    cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

    engine::EngineConfig cfg_b = server_cfg;
    cfg_b.sync_client_id = "window-b";
    cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::vector<TranscriptSnapshot> expected_alpha;
    std::vector<TranscriptSnapshot> expected_beta;

    // Phases 1-4 (live dual-window fault isolation & recovery).
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "start sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "start ServerSync for window-b");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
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
        test::require(win_a.ready() && win_b.ready(), "Phase 1: both desktop windows synchronized");

        // Phase 1: window-a views alpha, window-b views beta.
        const auto alpha_a = win_a.tab("alpha");
        const auto beta_b = win_b.tab("beta");
        alpha_id = alpha_a.session_id;
        beta_id = beta_b.session_id;
        test::require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                      "Phase 1: distinct alpha and beta sessions provisioned");
        test::require(win_b.tab("alpha").session_id == alpha_id &&
                          win_a.tab("beta").session_id == beta_id,
                      "Phase 1: both windows agree on alpha and beta session IDs");
        const std::string beta_sid = std::to_string(beta_id);

        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(beta_b, [&] { pump_all(); });
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Submit concurrent Turn 1 on alpha (window-a) and beta (window-b).
        win_a.type_and_submit(alpha_a, kAlphaPrompt1, [&] { pump_all(4); });
        win_b.type_and_submit(beta_b, kBetaPrompt1, [&] { pump_all(4); });

        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(beta_id);
            if (va && vb &&
                test::is_visible_stream_prefix(va->streaming_text(), kAlphaPartial1) &&
                test::is_visible_stream_prefix(vb->streaming_text(), kBetaPartial1) &&
                win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                win_b.cursor_look(beta_id) == sync::CursorLook::Pulse) {
                break;
            }
        }
        test::require(alpha_sends == 1u && beta_sends == 1u && host.spawned_specs().size() == 2u,
                      "Phase 2: both drivers spawned and received prompts");
        {
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(beta_id);
            test::require(va && vb &&
                              test::is_visible_stream_prefix(va->streaming_text(), kAlphaPartial1) &&
                              test::is_visible_stream_prefix(vb->streaming_text(), kBetaPartial1) &&
                              win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                              win_b.cursor_look(beta_id) == sync::CursorLook::Pulse,
                          "Phase 2: alpha and beta streaming concurrently with CursorLook::Pulse");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Crash ONLY alpha (exit 137) while beta is actively streaming.
        host.inject_exit("alpha", 137);
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* st = win_a.session_status(alpha_id);
            if (st && st->driver_down && st->has_terminal_error &&
                st->last_exit_status.value_or(0) == 137) {
                break;
            }
        }
        {
            const auto* st_a = win_a.session_status(alpha_id);
            const auto banner_a = win_a.status_banner(alpha_id);
            test::require(st_a != nullptr && st_a->driver_down && st_a->has_terminal_error &&
                              st_a->last_exit_status.value_or(0) == 137 &&
                              banner_a.has_value() && banner_a->active,
                          "Phase 3: window-a observed alpha driver_down + terminal error (exit 137) + active banner");
            test::require(win_a.cursor_look(alpha_id) == sync::CursorLook::Red,
                          "Phase 3: alpha cursor shows CursorLook::Red");
        }
        {
            const auto* drv_b = server.drivers().session(beta_sid);
            const auto* st_b = win_b.session_status(beta_id);
            const auto* vb = win_b.transcript(beta_id);
            test::require(drv_b != nullptr && drv_b->open_turn == 1 &&
                              (!st_b || (!st_b->has_terminal_error && !st_b->driver_down)) &&
                              win_b.cursor_look(beta_id) == sync::CursorLook::Pulse &&
                              vb && test::is_visible_stream_prefix(vb->streaming_text(), kBetaPartial1),
                          "Phase 3: window-b observed beta streaming uninterrupted with zero fault bleed");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Complete beta cleanly while alpha remains crashed.
        test::enqueue_completion(host, "beta", kBetaTail1, kBetaFull1);
        pump_all();
        {
            const auto* vb = win_b.transcript(beta_id);
            test::require(vb && vb->streaming_text().empty() && vb->committed_entries().size() == 2 &&
                              vb->committed_entries()[0].kind == window::TranscriptEntryKind::Person &&
                              vb->committed_entries()[0].text == kBetaPrompt1 &&
                              vb->committed_entries()[1].kind == window::TranscriptEntryKind::Ai &&
                              vb->committed_entries()[1].closed &&
                              vb->committed_entries()[1].text == kBetaFull1 &&
                              win_b.cursor_look(beta_id) == sync::CursorLook::Grey,
                          "Phase 3: beta settled cleanly (2 entries, CursorLook::Grey) while alpha was crashed");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 4: Explicit recovery Turn 2 on alpha from window-a -> respawns cleanly (spawned_specs == 3).
        win_a.type_and_submit(alpha_a, kAlphaPrompt2, [&] { pump_all(4); });
        test::require(alpha_sends == 2u && host.spawned_specs().size() == 3u,
                      "Phase 4: recovery Turn 2 spawned fresh alpha driver (#3)");

        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            if (va && test::is_visible_stream_prefix(va->streaming_text(), kAlphaPartial2)) {
                break;
            }
        }
        {
            const auto* va = win_a.transcript(alpha_id);
            test::require(va && test::is_visible_stream_prefix(va->streaming_text(), kAlphaPartial2),
                          "Phase 4: alpha recovery Turn 2 streamed cleanly");
        }
        test::enqueue_completion(host, "alpha", kAlphaTail2, kAlphaFull2);
        pump_all();

        {
            const auto* st_a = win_a.session_status(alpha_id);
            const auto banner_a = win_a.status_banner(alpha_id);
            test::require(st_a != nullptr && !st_a->driver_down && !st_a->has_terminal_error &&
                              (!banner_a.has_value() || !banner_a->active) &&
                              win_a.cursor_look(alpha_id) == sync::CursorLook::Grey,
                          "Phase 4: alpha cleared error state and banner after recovery Turn 2");
            test::require(count_pending_outbox_rows(server.store()) == 0,
                          "Phase 4: prompt outbox empty after recovery");
        }

        expected_alpha = snapshot_transcript(win_a.transcript(alpha_id));
        expected_beta = snapshot_transcript(win_b.transcript(beta_id));
        test::require(expected_alpha.size() >= 3 &&
                          expected_alpha[0].text == kAlphaPrompt1 &&
                          expected_alpha[expected_alpha.size() - 2].text == kAlphaPrompt2 &&
                          expected_alpha.back().text == kAlphaFull2 &&
                          expected_alpha.back().closed,
                      "Phase 4: alpha transcript holds Turn 1 + recovery Turn 2");
        test::require(expected_beta.size() == 2 &&
                          expected_beta[0].text == kBetaPrompt1 &&
                          expected_beta[1].text == kBetaFull1,
                      "Phase 4: beta transcript holds clean Turn 1");

        // Cross-check both AIs on both windows.
        win_a.select(win_a.tab("beta"), [&] { pump_all(4); });
        win_b.select(win_b.tab("alpha"), [&] { pump_all(4); });
        test::require(transcripts_equal(snapshot_transcript(win_a.transcript(beta_id)), expected_beta) &&
                          transcripts_equal(snapshot_transcript(win_b.transcript(alpha_id)), expected_alpha),
                      "Phase 4: both windows match verbatim across both AIs");
        {
            const auto* st_b_alpha = win_b.session_status(alpha_id);
            const auto* st_a_beta = win_a.session_status(beta_id);
            test::require((!st_b_alpha || (!st_b_alpha->driver_down && !st_b_alpha->has_terminal_error)) &&
                              (!st_a_beta || (!st_a_beta->driver_down && !st_a_beta->has_terminal_error)),
                          "Phase 4: clean status on both AIs across both windows");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4 (reopen): Full server + both-window reopen preserves all entries verbatim with zero spawns/replay.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "Phase 4 reopen: UnifiedServerEngine");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "Phase 4 reopen: restart sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(3);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "Phase 4 reopen: restart ServerSync for window-b");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "Phase 4 reopen: tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready(), "Phase 4 reopen: both windows synchronized");

        WindowPeer* windows[2] = {&win_a, &win_b};
        for (WindowPeer* w : windows) {
            test::require(w->tab("alpha").session_id == alpha_id &&
                              w->tab("beta").session_id == beta_id,
                          "Phase 4 reopen: resolved identical session IDs");
            w->select(w->tab("alpha"), [&] { pump_all(4); });
            test::require(transcripts_equal(snapshot_transcript(w->transcript(alpha_id)), expected_alpha),
                          "Phase 4 reopen: alpha transcript preserved verbatim");
            w->verify_render_clean();

            w->select(w->tab("beta"), [&] { pump_all(4); });
            test::require(transcripts_equal(snapshot_transcript(w->transcript(beta_id)), expected_beta),
                          "Phase 4 reopen: beta transcript preserved verbatim");
            w->verify_render_clean();
        }

        test::require(alpha_sends == 2u && beta_sends == 1u && host.spawned_specs().size() == 3u,
                      "Phase 4 reopen: zero duplicate driver spawns or prompt replay");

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
        test_desktop_two_windows_fault_isolation(argv[1]);
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
    std::cout << "PASS: app_engine_desktop_two_windows_fault_isolation_test\n";
    return 0;
}
