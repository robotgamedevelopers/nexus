#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kValidPrompt[] = "Valid Turn 1 right after refused inputs.";
constexpr char kValidPartial[] = "Valid reply ";
constexpr char kValidSuffix[] = "settled.";
constexpr char kValidAnswer[] = "Valid reply settled.";

std::size_t outbox_row_count(store::Store& store) {
    auto tx = store.begin();
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

void test_prompt_validation_and_continuity(const char* repo_root) {
    Scratch state("nexus-pval");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kValidPrompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"pv-t1"}}})",
                make_text_delta(kValidPartial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b80b";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha has a valid primary session");
        desktop.select(alpha);
        desktop.verify_render_clean();

        // 1. Press Enter on empty composer -> zero outbox rows, zero spawns, zero transcript pollution.
        {
            nexus::core::interface::Input enter;
            enter.kind = nexus::core::interface::InputKind::key_down;
            enter.key_sym = 13;
            nexus::app::test::send_with_enter(desktop.window(), enter);
            desktop.pump();
            require(outbox_row_count(server.store()) == 0u && sends == 0u && host.spawned_specs().empty(),
                    "empty composer Enter produced zero outbox rows and zero spawns");
            const auto* view = desktop.transcript(alpha_id);
            require(!view || (view->committed_entries().empty() && view->streaming_text().empty()),
                    "empty composer Enter left transcript clean");
            desktop.verify_render_clean();
        }

        // 2. Press Enter on whitespace-only composer ("   \t\n  ") -> refused, zero spawns, zero pollution.
        {
            nexus::core::interface::Input text;
            text.kind = nexus::core::interface::InputKind::text;
            text.text = "   \t\n  ";
            desktop.window().route_input(text);
            nexus::core::interface::Input enter;
            enter.kind = nexus::core::interface::InputKind::key_down;
            enter.key_sym = 13;
            nexus::app::test::send_with_enter(desktop.window(), enter);
            desktop.pump();
            require(outbox_row_count(server.store()) == 0u && sends == 0u && host.spawned_specs().empty(),
                    "whitespace-only composer Enter produced zero outbox rows and zero spawns");
            const auto* view = desktop.transcript(alpha_id);
            require(!view || (view->committed_entries().empty() && view->streaming_text().empty()),
                    "whitespace-only composer Enter left transcript clean");
            desktop.shell().draft_for_session(alpha_id).text.clear();
            desktop.verify_render_clean();
        }

        // 3. Send oversized prompt (>256 KiB) and non-canonical sids ("0", "01", "bogus") over WindowSync.
        auto expect_wire_refusal = [&](std::string sid, std::string prompt, const char* label) {
            // Drain any prior results first.
            (void)desktop.window_sync()->take_command_results();
            sync::SubmitPromptRequest req;
            req.session_id = std::move(sid);
            req.prompt = std::move(prompt);
            const auto payload = sync::encode_submit_prompt_payload(req);
            std::uint64_t cmd_seq = 0;
            const auto st = desktop.window_sync()->send_command(
                sync::kCmdSessionSubmitPrompt,
                store::ByteSpan(payload.data(), payload.size()),
                &cmd_seq);
            require(st.is_ok() && cmd_seq != 0, label);

            bool saw_refusal = false;
            for (unsigned i = 0; i < 32 && !saw_refusal; ++i) {
                server.pump_sync();
                (void)desktop.window_sync()->tick();
                for (const auto& res : desktop.window_sync()->take_command_results()) {
                    if (res.cmd_seq == cmd_seq) {
                        require(!res.accepted, label);
                        saw_refusal = true;
                    }
                }
            }
            require(saw_refusal, label);
            require(outbox_row_count(server.store()) == 0u && sends == 0u && host.spawned_specs().empty(),
                    label);
        };

        expect_wire_refusal(alpha_sid, std::string(sync::kMaxPromptBytes + 1u, 'x'),
                            "oversized prompt (>256 KiB) cleanly refused");
        expect_wire_refusal("0", "zero sid prompt", "non-canonical sid '0' cleanly refused");
        expect_wire_refusal("01", "leading-zero sid prompt", "non-canonical sid '01' cleanly refused");
        expect_wire_refusal("bogus", "non-numeric sid prompt", "non-canonical sid 'bogus' cleanly refused");
        desktop.verify_render_clean();

        // 4. Immediately submit a valid Turn 1 -> clean streaming & settlement (2 entries).
        desktop.type_and_submit(alpha, kValidPrompt);
        const auto* t1_stream = wait_for_stream(desktop, alpha_id);
        require(sends == 1u && t1_stream &&
                    is_visible_stream_prefix(t1_stream->streaming_text(), kValidPartial),
                "valid Turn 1 streamed cleanly right after refused inputs");
        enqueue_completion(host, "alpha", kValidSuffix, kValidAnswer);
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    return view && view->streaming_text().empty() && view->committed_entries().size() == 2 &&
                           view->committed_entries()[0].text == kValidPrompt &&
                           view->committed_entries()[1].text == kValidAnswer;
                }),
                "valid Turn 1 settled cleanly (2 entries)");
        desktop.verify_render_clean();
        require(outbox_row_count(server.store()) == 0u && sends == 1u && host.spawned_specs().size() == 1u,
                "exact single dispatch with clean outbox");
    }

    // 5. Full server + desktop reopen: Turn 1 persists verbatim with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty() && view->committed_entries().size() == 2 &&
                    view->committed_entries()[0].text == kValidPrompt &&
                    view->committed_entries()[1].text == kValidAnswer,
                "reopened desktop window preserved Turn 1 verbatim");
        desktop.verify_render_clean();
        require(sends == 1u && host.spawned_specs().size() == 1u,
                "reopen did not replay Turn 1");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_prompt_validation_and_continuity(argv[1]);
        std::cout << "desktop prompt validation and session continuity: 5/5 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
