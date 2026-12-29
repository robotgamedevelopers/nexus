#include "desktop_test_harness.h"

#include "../drivers/bus_given.h"

#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1 before simulated dispatch crash.";
constexpr char kTurn1Partial[] = "Turn 1 partial ";
constexpr char kTurn1Suffix[] = "settled.";
constexpr char kTurn1Answer[] = "Turn 1 partial settled.";

// Handed over by a server that died before the driver had stored it: it goes once, first (v1 stores a prompt in the step
// that counts it).
constexpr char kReqAPrompt[] = "Req A, whose server died before the driver had it.";
constexpr char kReqAPartial[] = "Req A sent ";
constexpr char kReqASuffix[] = "after all.";
constexpr char kReqAAnswer[] = "Req A sent after all.";
// Handed over, and in the driver's record already: never again.
constexpr char kReqCPrompt[] = "Req C, which the driver had stored: never twice.";
constexpr char kReqBPrompt[] = "Req B queued behind crashed Req A: MUST DRAIN ONCE.";
constexpr char kReqBPartial[] = "Req B drained ";
constexpr char kReqBSuffix[] = "cleanly.";
constexpr char kReqBAnswer[] = "Req B drained cleanly.";

std::size_t outbox_row_count(store::Store& store) {
    auto tx = store.begin();
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

void test_outbox_crash_during_dispatch_recovery(const char* repo_root) {
    Scratch state("nexus-obxcrash");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned t1_sends = 0;
    unsigned req_a_sends = 0;
    unsigned req_b_sends = 0;
    unsigned req_c_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++t1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"obx-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kReqAPrompt) != std::string_view::npos) {
            ++req_a_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"obx-ra"}}})",
                make_text_delta(kReqAPartial),
            };
        }
        if (line.find(kReqCPrompt) != std::string_view::npos) {
            ++req_c_sends;
            return {};
        }
        if (line.find(kReqBPrompt) != std::string_view::npos) {
            ++req_b_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"obx-rb"}}})",
                make_text_delta(kReqBPartial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b80c";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::string req_a_id;
    std::string req_b_id;

    // 1 & 2. Complete Turn 1, then inject crashed Dispatching (req_a) + Queued (req_b) before closing.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        {
            Desktop desktop(server, config);
            const auto alpha = desktop.tab("alpha");
            alpha_id = alpha.session_id;
            require(alpha_id != 0, "alpha has a valid primary session");
            desktop.select(alpha);

            desktop.type_and_submit(alpha, kTurn1Prompt);
            const auto* t1_stream = wait_for_stream(desktop, alpha_id);
            require(t1_sends == 1u && t1_stream &&
                        is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                    "turn 1 displayed streaming prefix");
            enqueue_completion(host, "alpha", kTurn1Suffix, kTurn1Answer);
            require(desktop.pump_until([&] {
                        const auto* view = desktop.transcript(alpha_id);
                        return view && view->streaming_text().empty() && view->committed_entries().size() == 2 &&
                               view->committed_entries()[0].text == kTurn1Prompt &&
                               view->committed_entries()[1].text == kTurn1Answer;
                    }),
                    "turn 1 settled cleanly (2 entries)");
            desktop.verify_render_clean();
        }
        // Desktop closed; inject req_a (claimed -> Dispatching) and req_b (Queued) into A2 Store,
        // then drop server without pumping to simulate hard process crash mid-dispatch.
        const std::string alpha_sid = std::to_string(alpha_id);
        require(server.store().transact([&](store::Transaction& tx) -> store::Status {
                    sync::SyncCommand cmd_a;
                    cmd_a.client_id = "crash-win";
                    cmd_a.client_epoch = 1;
                    cmd_a.cmd_seq = 101;
                    cmd_a.name = sync::kCmdSessionSubmitPrompt;
                    sync::SubmitPromptRequest req_a{alpha_sid, kReqAPrompt};
                    if (auto st = sync::enqueue_prompt_in_tx(tx, cmd_a, req_a, req_a_id); !st.is_ok()) {
                        return st;
                    }
                    sync::SyncCommand cmd_b;
                    cmd_b.client_id = "crash-win";
                    cmd_b.client_epoch = 1;
                    cmd_b.cmd_seq = 102;
                    cmd_b.name = sync::kCmdSessionSubmitPrompt;
                    sync::SubmitPromptRequest req_b{alpha_sid, kReqBPrompt};
                    return sync::enqueue_prompt_in_tx(tx, cmd_b, req_b, req_b_id);
                }).is_ok(),
                "enqueue req_a and req_b into persisted outbox");
        require(!req_a_id.empty() && !req_b_id.empty() && req_a_id != req_b_id,
                "distinct request_ids assigned to req_a and req_b");

        std::optional<sync::PromptOutboxRecord> claimed;
        require(sync::claim_next_queued_prompt(server.store(), claimed).is_ok() &&
                    claimed.has_value() && claimed->request_id == req_a_id &&
                    claimed->state == sync::PromptOutboxState::Dispatching,
                "claimed req_a into Dispatching while req_b remains Queued");
        require(outbox_row_count(server.store()) == 2u, "2 outbox rows persisted before simulated crash");
    }

    // 3. Reopen server + Desktop: req_a goes once, ahead of req_b, which was sent after it.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server after crash: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* ra_stream = wait_for_stream(desktop, alpha_id);
        require(req_a_sends == 1u && req_b_sends == 0u && ra_stream &&
                    is_visible_stream_prefix(ra_stream->streaming_text(), kReqAPartial),
                "req_a, lost by the server that died, went first");
        enqueue_completion(host, "alpha", kReqASuffix, kReqAAnswer);
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    return req_b_sends == 1u && view && is_visible_stream_prefix(view->streaming_text(), kReqBPartial);
                }),
                "req_b followed it");
        require(req_a_sends == 1u, "each went once");
        const auto* status = desktop.shell().session_status_for(alpha_id);
        require(status == nullptr || !status->uncertain_dispatch, "nothing is said of a delivery in doubt");
        desktop.verify_render_clean();

        // Complete req_b cleanly -> 6 committed entries total.
        enqueue_completion(host, "alpha", kReqBSuffix, kReqBAnswer);
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    return view && view->streaming_text().empty() && view->committed_entries().size() == 6 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kTurn1Answer &&
                           view->committed_entries()[2].text == kReqAPrompt &&
                           view->committed_entries()[3].text == kReqAAnswer &&
                           view->committed_entries()[4].text == kReqBPrompt &&
                           view->committed_entries()[5].text == kReqBAnswer;
                }),
                "both settled, in the order they were sent");
        require(outbox_row_count(server.store()) == 0u, "outbox fully drained after recovery");
        // The evidence is the driver's own, stored with the prompt.
        require(drivers::person_given(server.store(), std::to_string(alpha_id)) == req_b_id, "the record names req_b");
        // A server that dies after the driver stored the prompt, and before the outbox is told.
        std::string req_c_id;
        require(server.store().transact([&](store::Transaction& tx) -> store::Status {
                    sync::SyncCommand cmd;
                    cmd.client_id = "crash-win";
                    cmd.client_epoch = 1;
                    cmd.cmd_seq = 103;
                    cmd.name = sync::kCmdSessionSubmitPrompt;
                    const std::string sid = std::to_string(alpha_id);
                    if (auto st = sync::enqueue_prompt_in_tx(tx, cmd, {sid, kReqCPrompt}, req_c_id); !st.is_ok()) return st;
                    return tx.put(std::string(drivers::kPersonGivenKind), sid,
                                  store::Bytes(req_c_id.begin(), req_c_id.end()), store::SchemaVersion{1, 1, 1});
                }).is_ok(), "req_c stored");
        std::optional<sync::PromptOutboxRecord> claimed;
        require(sync::claim_next_queued_prompt(server.store(), claimed).is_ok() && claimed && claimed->request_id == req_c_id,
                "req_c is being handed over");
        desktop.verify_render_clean();
    }

    // 4. Full second reopen: outbox remains empty, transcripts preserved, zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("second reopen server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "second reopen retained alpha session identity");
        desktop.select(alpha);
        desktop.pump();

        require(outbox_row_count(server.store()) == 0u, "outbox empty on second reopen");
        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty() && view->committed_entries().size() == 6 &&
                    view->committed_entries()[0].text == kTurn1Prompt &&
                    view->committed_entries()[1].text == kTurn1Answer &&
                    view->committed_entries()[2].text == kReqAPrompt &&
                           view->committed_entries()[3].text == kReqAAnswer &&
                           view->committed_entries()[4].text == kReqBPrompt &&
                    view->committed_entries()[5].text == kReqBAnswer,
                "second reopen preserved Turn 1 and req_b verbatim");
        desktop.verify_render_clean();
        require(t1_sends == 1u && req_a_sends == 1u && req_b_sends == 1u && req_c_sends == 0u,
                "zero replay across both reopens (t1=1, req_a=1, req_b=1, req_c=0)");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_outbox_crash_during_dispatch_recovery(argv[1]);
        std::cout << "desktop outbox crash-during-dispatch recovery: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
