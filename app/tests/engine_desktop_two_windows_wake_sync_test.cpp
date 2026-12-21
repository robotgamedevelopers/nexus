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
namespace test = nexus::app::test;

constexpr char kOneShotBody[] = "two-windows-oneshot-wake-60s";
constexpr char kOneShotPartial[] = "One-shot wake reply ";
constexpr char kOneShotSuffix[] = "settled.";
constexpr char kOneShotFull[] = "One-shot wake reply settled.";

constexpr char kRepeatKey[] = "sync-hb";
constexpr char kRepeatBody[] = "two-windows-repeating-wake-5m";
constexpr char kRepeatPartial[] = "Repeating wake reply ";
constexpr char kRepeatSuffix[] = "settled.";
constexpr char kRepeatFull[] = "Repeating wake reply settled.";

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName;
    };
    return options;
}

class WindowPeer {
public:
    explicit WindowPeer(const engine::EngineConfig& config) : window_(config) {}

    template <class Channel>
    void open(Channel& channel) {
        window_.shell().set_hide_mode(false); // Compare complete wake envelopes across both windows.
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

    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

    sync::CursorLook cursor_look(std::uint64_t sid) {
        return window_.shell().cursor_for_session(sid).state().look;
    }

private:
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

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

void verify_transcript_matches(const window::SessionTranscript* tx,
                               const std::vector<TranscriptSnapshot>& expected,
                               const char* label) {
    test::require(tx != nullptr && tx->streaming_text().empty(), label);
    const auto& entries = tx->committed_entries();
    test::require(entries.size() == expected.size(), label);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        test::require(entries[i].kind == expected[i].kind &&
                          entries[i].closed == expected[i].closed &&
                          entries[i].text == expected[i].text,
                      label);
    }
}

void run_two_windows_wake_sync_test(const char* repo_root) {
    test::Scratch state("nexus-2w-wake");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned oneshot_sends = 0;
    unsigned repeat_sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kOneShotBody) != std::string_view::npos) {
            ++oneshot_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2ww-os"}}})",
                test::make_text_delta(kOneShotPartial),
            };
        }
        if (line.find(kRepeatBody) != std::string_view::npos) {
            ++repeat_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2ww-rep"}}})",
                test::make_text_delta(kRepeatPartial),
            };
        }
        return {};
    });

    bus::ManualClock clock(1'700'000'000'000ULL);
    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b83b";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::vector<TranscriptSnapshot> settled_transcript;

    // Phases 1-3: Boot 2 simultaneous windows, one-shot 60s wake, repeating 5m wake + cancel.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "start Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        sync::MemoryChannelPair link_b;
        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        test::require(sync_b.start().is_ok(), "start Window B ServerSync");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 8) {
            for (unsigned r = 0; r < rounds; ++r) {
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };
        auto pump_until = [&](auto&& pred, unsigned max_rounds = 48) {
            for (unsigned i = 0; i < max_rounds; ++i) {
                if (pred()) return true;
                pump_all(2);
            }
            return pred();
        };

        // Phase 1: Baseline clean state on both windows.
        pump_all();
        test::require(win_a.ready() && win_b.ready(), "both windows became ready");
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
                      "both windows bound to same alpha session_id");
        alpha_id = alpha_a.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);
        test::require(server.drivers().start_driver(alpha_sid).is_ok(), "start alpha driver online");
        pump_all();
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: One-shot wake (in = "60s") -> fires at the deadline & settles identically on BOTH windows.
        bus::ScheduleRequest os_req;
        os_req.author_ai = "alpha";
        os_req.to = "alpha";
        os_req.subject = "oneshot-60s";
        os_req.body = kOneShotBody;
        os_req.in = "60s";
        os_req.key = "sync-oneshot";
        const auto os_res = server.bus().schedule(os_req);
        test::require(os_res.status.ok && !os_res.id.empty(), "scheduled one-shot 60s wake");

        clock.advance(59'999ULL);
        pump_all(6);
        test::require(oneshot_sends == 0u && repeat_sends == 0u,
                      "one-shot wake stayed pending one millisecond before its deadline");

        clock.advance(1ULL);
        test::require(pump_until([&] {
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return oneshot_sends == 1u && ta && tb &&
                                 test::is_visible_stream_prefix(ta->streaming_text(), kOneShotPartial) &&
                                 test::is_visible_stream_prefix(tb->streaming_text(), kOneShotPartial);
                      }, 64),
                      "one-shot wake fired once at 60s and streamed to BOTH windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "alpha", kOneShotSuffix, kOneShotFull);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return drv && drv->open_turn == 0 &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 ta && ta->streaming_text().empty() && ta->committed_entries().size() == 2 &&
                                 tb && tb->streaming_text().empty() && tb->committed_entries().size() == 2 &&
                                 ta->committed_entries()[1].text == kOneShotFull &&
                                 tb->committed_entries()[1].text == kOneShotFull;
                      }),
                      "one-shot wake settled identically on BOTH windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Repeating wake (every = "5m", key = "sync-hb") -> at 5m fires once on BOTH windows,
        // then cancel key = "sync-hb" and advance +10m -> zero further fires on either window.
        bus::ScheduleRequest rep_req;
        rep_req.author_ai = "alpha";
        rep_req.to = "alpha";
        rep_req.subject = "sync-hb";
        rep_req.body = kRepeatBody;
        rep_req.every = "5m";
        rep_req.key = kRepeatKey;
        const auto rep_res = server.bus().schedule(rep_req);
        test::require(rep_res.status.ok && !rep_res.id.empty() && rep_res.every_ms == 300'000ULL,
                      "scheduled repeating 5m wake sync-hb");

        clock.advance(299'999ULL);
        pump_all(6);
        test::require(oneshot_sends == 1u && repeat_sends == 0u,
                      "repeating wake stayed pending one millisecond before its deadline");
        clock.advance(1ULL);
        test::require(pump_until([&] {
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return repeat_sends == 1u && ta && tb &&
                                 test::is_visible_stream_prefix(ta->streaming_text(), kRepeatPartial) &&
                                 test::is_visible_stream_prefix(tb->streaming_text(), kRepeatPartial);
                      }, 64),
                      "repeating wake fired once at 5m and streamed to BOTH windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "alpha", kRepeatSuffix, kRepeatFull);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return drv && drv->open_turn == 0 &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 ta && ta->streaming_text().empty() && ta->committed_entries().size() == 4 &&
                                 tb && tb->streaming_text().empty() && tb->committed_entries().size() == 4 &&
                                 ta->committed_entries()[3].text == kRepeatFull &&
                                 tb->committed_entries()[3].text == kRepeatFull;
                      }),
                      "repeating wake settled identically on BOTH windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::require(server.bus().cancel_wake("alpha", rep_res.id).ok, "cancel repeating wake sync-hb");
        clock.advance(600'000ULL);
        pump_all(6);
        test::require(oneshot_sends == 1u && repeat_sends == 1u && host.spawned_specs().size() == 1u,
                      "+10m after cancel had zero further fires on either window");

        settled_transcript = snapshot_transcript(win_a.transcript(alpha_id));
        verify_transcript_matches(win_b.transcript(alpha_id), settled_transcript,
                                  "Window B transcript matches Window A verbatim");

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4: Full server + both-window reopen + advance +10m -> zero spawns, zero fires/replay,
    // full transcript preserved verbatim on BOTH windows.
    {
        const std::size_t spawns_before_reopen = host.spawned_specs().size();
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "reopen UnifiedServerEngine");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "reopen Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        sync::MemoryChannelPair link_b;
        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        test::require(sync_b.start().is_ok(), "reopen Window B ServerSync");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 8) {
            for (unsigned r = 0; r < rounds; ++r) {
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick reopened Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };
        pump_all();
        test::require(win_a.ready() && win_b.ready(), "both reopened windows became ready");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id,
                      "reopen preserved alpha session identity on both windows");
        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);

        clock.advance(600'000ULL);
        pump_all(6);

        verify_transcript_matches(win_a.transcript(alpha_id), settled_transcript,
                                  "reopened Window A preserved full transcript verbatim");
        verify_transcript_matches(win_b.transcript(alpha_id), settled_transcript,
                                  "reopened Window B preserved full transcript verbatim");
        test::require(oneshot_sends == 1u && repeat_sends == 1u &&
                          host.spawned_specs().size() == spawns_before_reopen,
                      "reopen +10m had zero spawns and zero further fires/replay");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    std::cout << "desktop two-windows wake sync: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        run_two_windows_wake_sync_test(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
