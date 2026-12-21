#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kWakeKey[] = "hb";
constexpr char kV1Body[] = "hb-v1";
constexpr char kV1Partial[] = "Heartbeat v1 reply ";
constexpr char kV1Suffix[] = "settled.";
constexpr char kV1Full[] = "Heartbeat v1 reply settled.";

constexpr char kV2Body[] = "hb-v2";
constexpr char kV2Partial[] = "Heartbeat v2 reply ";
constexpr char kV2Suffix[] = "settled.";
constexpr char kV2Full[] = "Heartbeat v2 reply settled.";

void test_repeating_wake_replace_reopen_and_cancel(const char* repo_root) {
    Scratch state("nexus-rw-rr");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    bus::ManualClock clock(1'700'000'000'000ULL);
    engine::EngineConfig base_cfg;
    base_cfg.state_dir = state.path.string();
    base_cfg.game_dir = repo_root;
    base_cfg.day1_bridge_nova_clis = false;
    base_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b837";
    base_cfg.clock_override = &clock;
    base_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::string alpha_sid;
    std::string replaced_wake_id;
    std::uint64_t replacement_due_ms = 0;
    std::vector<std::string> settled_texts;

    // Phases 1 & 2: Schedule hb (5m, hb-v1), fire once at +5m5s, replace same key hb (10m, hb-v2),
    // verify zero firing at +5m5s after replacement.
    {
        unsigned v1_sends = 0;
        unsigned v2_sends = 0;
        PerSessionMockHost host1([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
            if (seat != "alpha") return {};
            if (line.find(kV1Body) != std::string_view::npos) {
                ++v1_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rw-v1"}}})",
                    make_text_delta(kV1Partial),
                };
            }
            if (line.find(kV2Body) != std::string_view::npos) {
                ++v2_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rw-v2"}}})",
                    make_text_delta(kV2Partial),
                };
            }
            return {};
        });

        engine::EngineConfig cfg1 = base_cfg;
        cfg1.driver_process_host_override = &host1;
        engine::UnifiedServerEngine server(cfg1);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("server #1 open: " + opening.what);
        Desktop desktop(server, cfg1);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha has a valid primary session");
        desktop.select(alpha);
        require(server.drivers().start_driver(alpha_sid).is_ok(), "start alpha driver online");
        desktop.pump();
        desktop.verify_render_clean();

        // Phase 1: Schedule hb (every=5m, body=hb-v1), advance +5m5s -> fires once & settles cleanly.
        bus::ScheduleRequest req1;
        req1.author_ai = "alpha";
        req1.to = "alpha";
        req1.subject = "hb-v1";
        req1.body = kV1Body;
        req1.every = "5m";
        req1.key = kWakeKey;
        const auto r1 = server.bus().schedule(req1);
        require(r1.status.ok && !r1.id.empty() && r1.every_ms == 300'000ULL,
                "scheduled hb-v1 repeating wake (5m)");

        clock.advance(305'000ULL);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* view = desktop.transcript(alpha_id);
                    return v1_sends == 1u && view &&
                           is_visible_stream_prefix(view->streaming_text(), kV1Partial);
                }, 64),
                "hb-v1 fired once at +5m5s and streamed cleanly");
        desktop.verify_render_clean();

        enqueue_completion(host1, "alpha", kV1Suffix, kV1Full);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 2 &&
                           view->committed_entries()[0].text.find(kV1Body) != std::string::npos &&
                           view->committed_entries()[1].text == kV1Full;
                }),
                "hb-v1 settled cleanly");
        desktop.verify_render_clean();

        // Phase 2: Replace repeating wake using SAME key = "hb" with every = "10m", body = "hb-v2".
        bus::ScheduleRequest req2;
        req2.author_ai = "alpha";
        req2.to = "alpha";
        req2.subject = "hb-v2";
        req2.body = kV2Body;
        req2.every = "10m";
        req2.key = kWakeKey;
        const auto r2 = server.bus().schedule(req2);
        require(r2.status.ok && !r2.id.empty() && r2.every_ms == 600'000ULL,
                "replaced hb repeating wake with 10m hb-v2");
        replaced_wake_id = r2.id;
        replacement_due_ms = clock.now_ms() + r2.every_ms;

        // Advance +5m5s (past old 5m cadence, before new 10m cadence) -> MUST NOT fire!
        clock.advance(305'000ULL);
        for (unsigned i = 0; i < 6; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }
        require(v1_sends == 1u && v2_sends == 0u &&
                    server.drivers().session(alpha_sid)->open_turn == 0,
                "no ghost hb-v1 firing and no premature hb-v2 firing at +5m5s");
        desktop.verify_render_clean();
    }

    // Phase 3: Reopen server #2 + window shell BEFORE hb-v2's 10m deadline -> zero premature spawn/fire,
    // bring alpha online (still zero premature fire), advance past 10m deadline -> hb-v2 fires ONCE, then cancel hb.
    {
        unsigned v1_sends2 = 0;
        unsigned v2_sends2 = 0;
        PerSessionMockHost host2([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
            if (seat != "alpha") return {};
            if (line.find(kV1Body) != std::string_view::npos) {
                ++v1_sends2;
                return {};
            }
            if (line.find(kV2Body) != std::string_view::npos) {
                ++v2_sends2;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rw-v2-live"}}})",
                    make_text_delta(kV2Partial),
                };
            }
            return {};
        });

        engine::EngineConfig cfg2 = base_cfg;
        cfg2.driver_process_host_override = &host2;
        engine::UnifiedServerEngine server(cfg2);
        const auto reopening = server.open();
        if (!reopening.ok()) throw std::runtime_error("server #2 reopen: " + reopening.what);
        Desktop desktop(server, cfg2);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopen #1 kept alpha session identity");
        desktop.select(alpha);
        for (unsigned i = 0; i < 4; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }
        require(host2.spawned_specs().empty() && v1_sends2 == 0u && v2_sends2 == 0u,
                "reopen before hb-v2 deadline had zero premature spawns or fires");
        desktop.verify_render_clean();

        // Bring alpha online -> still before 10m deadline, so zero premature fire!
        require(server.drivers().start_driver(alpha_sid).is_ok(), "bring alpha online after reopen");
        for (unsigned i = 0; i < 4; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }
        require(host2.spawned_specs().size() == 1u && v1_sends2 == 0u && v2_sends2 == 0u,
                "bringing alpha online before 10m deadline had zero premature fire");

        // The replacement starts a new interval that survives the restart.
        clock.set(replacement_due_ms - 1);
        (void)server.tick_bus();
        desktop.pump();
        require(v1_sends2 == 0u && v2_sends2 == 0u &&
                    server.bus().scheduled("alpha").find(replaced_wake_id) != std::string::npos,
                "replacement still pending one millisecond before its deadline");
        clock.advance(1);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* view = desktop.transcript(alpha_id);
                    return v2_sends2 == 1u && v1_sends2 == 0u && view &&
                           is_visible_stream_prefix(view->streaming_text(), kV2Partial);
                }, 64),
                "hb-v2 fired once at 10m deadline after reopen (never hb-v1)");
        desktop.verify_render_clean();

        enqueue_completion(host2, "alpha", kV2Suffix, kV2Full);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 4 &&
                           view->committed_entries()[0].text.find(kV1Body) != std::string::npos &&
                           view->committed_entries()[1].text == kV1Full &&
                           view->committed_entries()[2].text.find(kV2Body) != std::string::npos &&
                           view->committed_entries()[3].text == kV2Full;
                }),
                "hb-v2 settled cleanly after reopen");
        desktop.verify_render_clean();

        const auto* view = desktop.transcript(alpha_id);
        for (const auto& e : view->committed_entries()) settled_texts.push_back(e.text);

        // Cancel key = "hb" before Phase 4 reopen.
        require(server.bus().cancel_wake("alpha", replaced_wake_id).ok, "cancel repeating wake hb");
        require(v1_sends2 == 0u && v2_sends2 == 1u && host2.spawned_specs().size() == 1u,
                "exact single hb-v2 fire before final reopen");
    }

    // Phase 4: Reopen server #3 + window shell after cancel, advance +30m -> zero spawns, zero fires,
    // full 4-entry transcript preserved verbatim.
    {
        unsigned sends3 = 0;
        PerSessionMockHost host3([&](const std::string&, std::string_view) -> std::vector<std::string> {
            ++sends3;
            return {};
        });

        engine::EngineConfig cfg3 = base_cfg;
        cfg3.driver_process_host_override = &host3;
        engine::UnifiedServerEngine server(cfg3);
        const auto reopening = server.open();
        if (!reopening.ok()) throw std::runtime_error("server #3 final reopen: " + reopening.what);
        Desktop desktop(server, cfg3);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "final reopen kept alpha session identity");
        desktop.select(alpha);

        require(server.bus().scheduled("alpha") == "No timed messages pending.",
                "neither timer returned after cancellation and restart");
        clock.advance(1'800'000ULL);
        for (unsigned i = 0; i < 6; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }

        const auto* view = desktop.transcript(alpha_id);
        require(host3.spawned_specs().empty() && sends3 == 0u &&
                    view && view->streaming_text().empty() &&
                    view->committed_entries().size() == settled_texts.size(),
                "final reopen +30m after cancel had zero spawns, zero fires, and preserved transcript");
        for (std::size_t i = 0; i < settled_texts.size(); ++i) {
            require(view->committed_entries()[i].text == settled_texts[i],
                    "final reopen preserved entry verbatim");
        }
        desktop.verify_render_clean();
    }

    std::cout << "desktop repeating wake replace + reopen: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_repeating_wake_replace_reopen_and_cancel(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
