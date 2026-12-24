#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace fs = std::filesystem;
namespace test = nexus::app::test;

constexpr char kAlphaTurn1Prompt[] = "Alpha admin baseline turn.";
constexpr char kAlphaTurn1Full[] = "Alpha admin baseline settled.";

constexpr char kBetaTurn1Prompt[] = "Beta non-admin baseline turn.";
constexpr char kBetaTurn1Partial[] = "Beta baseline ";
constexpr char kBetaTurn1Suffix[] = "settled.";
constexpr char kBetaTurn1Full[] = "Beta baseline settled.";

constexpr char kAlphaBoardText[] = "shared-board-item: v2 desktop release gates green";
constexpr char kAlphaPrivateText[] = "alpha-admin-private-note-never-for-beta";
constexpr char kBetaBoardReplyText[] = "beta-board-reply: verified shared board item";

constexpr char kBetaTurn2Prompt[] = "Beta Turn 2: confirm shared board item content.";
constexpr char kBetaTurn2Partial[] = "Beta read board: ";
constexpr char kBetaTurn2Suffix[] = "shared-board-item: v2 desktop release gates green";
constexpr char kBetaTurn2Full[] = "Beta read board: shared-board-item: v2 desktop release gates green";

constexpr char kUnauthorizedAlphaPrompt[] = "UNAUTHORIZED: non-admin window trying to prompt admin alpha.";

constexpr char kAlphaTurn2Prompt[] = "Alpha Turn 2: acknowledge beta board reply.";
constexpr char kAlphaTurn2Full[] = "Alpha read beta board reply: beta-board-reply: verified shared board item";

std::size_t count_pending_outbox_rows(store::Store& st) {
    auto tx = st.begin();
    test::require(tx != nullptr, "begin on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

void type_and_enter_raw(test::Desktop& desktop, const window::TabState& t, std::string_view text) {
    desktop.select(t);
    ci::Input in_text;
    in_text.kind = ci::InputKind::text;
    in_text.text = std::string(text);
    desktop.window().route_input(in_text);

    ci::Input in_enter;
    in_enter.kind = ci::InputKind::key_down;
    in_enter.key_sym = 13u;
    nexus::app::test::send_with_enter(desktop.window(), in_enter);
    desktop.pump();
}

void test_board_non_admin_visibility_and_reopen(const char* repo_root) {
    test::Scratch state("nexus-board-na");
    const auto config_dir = state.path / "nexus-config";
    fs::create_directory(config_dir);
    test::write_fixture(
        config_dir / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    // alpha is admin (disallowed in non-admin window); beta is non-admin (walled & allowed in non-admin window).
    test::write_fixture(
        config_dir / "ais.json",
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":false}]})");

    const auto bin_dir = state.path / "bin";
    fs::create_directories(bin_dir);
    const auto wall_exec_path = bin_dir / "nexus-wall-exec";
    test::write_fixture(wall_exec_path, "#!/bin/sh\nexit 0\n");
    fs::permissions(wall_exec_path, fs::perms::owner_all | fs::perms::group_exec | fs::perms::others_exec,
                    fs::perm_options::replace);
    const std::string binary = fs::exists("/usr/bin/true") ? "/usr/bin/true" : "/bin/true";
    test::write_fixture(config_dir / "driver-launch.json",
                        R"({"version":1,"binaries":{"claude":")" + binary + R"("}})");
    nexus::app::test::store_claude_fixture_tokens(config_dir);

    unsigned alpha_t1_sends = 0;
    unsigned alpha_t2_sends = 0;
    unsigned alpha_unauth_sends = 0;
    unsigned beta_t1_sends = 0;
    unsigned beta_t2_sends = 0;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha") {
            if (line.find(kUnauthorizedAlphaPrompt) != std::string_view::npos) {
                ++alpha_unauth_sends;
                return {};
            }
            if (line.find(kAlphaTurn1Prompt) != std::string_view::npos) {
                ++alpha_t1_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"bna-a1"}}})",
                    test::make_text_delta(kAlphaTurn1Full),
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                    std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                        kAlphaTurn1Full + R"("})",
                };
            }
            if (line.find(kAlphaTurn2Prompt) != std::string_view::npos) {
                ++alpha_t2_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"bna-a2"}}})",
                    test::make_text_delta(kAlphaTurn2Full),
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                    std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                        kAlphaTurn2Full + R"("})",
                };
            }
        }
        if (seat == "beta") {
            if (line.find(kBetaTurn1Prompt) != std::string_view::npos) {
                ++beta_t1_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"bna-b1"}}})",
                    test::make_text_delta(kBetaTurn1Partial),
                };
            }
            if (line.find(kBetaTurn2Prompt) != std::string_view::npos) {
                ++beta_t2_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"bna-b2"}}})",
                    test::make_text_delta(kBetaTurn2Partial),
                };
            }
        }
        return {};
    });

    bus::ManualClock clock(1'700'000'000'000ULL);
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b838";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.wall_exec_bin = wall_exec_path.generic_string();
    config.local_roster_window = true;
    config.allow_window_prompt = [](const std::string&, const std::string& ai) {
        return ai == "beta";
    };

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::string shared_id;
    std::string private_id;
    std::string beta_reply_id;

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);
        test::Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        const std::string beta_sid = std::to_string(beta_id);
        test::require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                      "alpha and beta have distinct primary sessions");

        // Phase 1: Baseline turns on non-admin beta (via window) and admin alpha (server-side) settle cleanly.
        desktop.select(beta);
        desktop.verify_render_clean();
        desktop.type_and_submit(beta, kBetaTurn1Prompt);
        const auto* b1_stream = test::wait_for_stream(desktop, beta_id);
        test::require(beta_t1_sends == 1u && b1_stream &&
                          test::is_visible_stream_prefix(b1_stream->streaming_text(), kBetaTurn1Partial),
                      "non-admin beta streamed baseline Turn 1");
        test::require(!host.spawned_specs().empty() && !host.spawned_specs()[0].argv.empty() &&
                          host.spawned_specs()[0].argv[0] != binary,
                      "non-admin beta launch wrapped by PlatformWallEnforcer");
        test::enqueue_completion(host, "beta", kBetaTurn1Suffix, kBetaTurn1Full);
        test::require(desktop.pump_until([&] {
                          const auto* drv = server.drivers().session(beta_sid);
                          const auto* view = desktop.transcript(beta_id);
                          return drv && drv->open_turn == 0 && view && view->streaming_text().empty() &&
                                 view->committed_entries().size() == 2 &&
                                 view->committed_entries()[0].text == kBetaTurn1Prompt &&
                                 view->committed_entries()[1].text == kBetaTurn1Full;
                      }),
                      "non-admin beta settled baseline Turn 1 cleanly");
        desktop.verify_render_clean();

        std::uint64_t alpha_turn1 = 0;
        test::require(server.drivers().submit_prompt(alpha_sid, kAlphaTurn1Prompt, &alpha_turn1, false).is_ok() &&
                          alpha_turn1 == 1u,
                      "admin alpha server-side baseline Turn 1 submitted");
        test::require(desktop.pump_until([&] {
                          const auto* snap = server.drivers().session(alpha_sid);
                          return alpha_t1_sends == 1u && snap && snap->open_turn == 0 &&
                                 snap->transcript.size() == 2 &&
                                 snap->transcript[1].text == kAlphaTurn1Full;
                      }),
                      "admin alpha baseline Turn 1 settled cleanly on server");
        test::require(!server.store().get(sync::kKindSessionTranscript, alpha_sid).has_value(),
                      "admin alpha transcript not leaked into non-admin window store projection");

        // Phase 2: alpha posts shared + private board notes; non-admin beta reads shared note (and cannot read private),
        // then incorporates shared board content into Turn 2 cleanly.
        {
            bus::BoardPostRequest req;
            req.author_ai = "alpha";
            req.text = kAlphaBoardText;
            const auto rc = server.bus().board_post(req);
            test::require(rc.status.ok && !rc.id.empty(), "alpha posted shared board entry");
            shared_id = rc.id;
        }
        {
            bus::BoardPostRequest req;
            req.author_ai = "alpha";
            req.to_ai = "alpha";
            req.text = kAlphaPrivateText;
            const auto rc = server.bus().board_post(req);
            test::require(rc.status.ok && !rc.id.empty(), "alpha posted private board entry");
            private_id = rc.id;
        }

        const std::string beta_listing = server.bus().board("beta", false);
        test::require(beta_listing.find(shared_id) != std::string::npos &&
                          beta_listing.find(private_id) == std::string::npos,
                      "beta board listing exposes shared note and hides alpha private note");

        bus::BoardNote read_note;
        std::string fmt;
        test::require(server.bus().board_read("beta", shared_id, read_note, fmt).ok &&
                          read_note.text == kAlphaBoardText,
                      "non-admin beta read exact shared board content");
        test::require(!server.bus().board_read("beta", private_id, read_note, fmt).ok,
                      "non-admin beta refused reading alpha private board note");

        desktop.type_and_submit(beta, kBetaTurn2Prompt);
        const auto* b2_stream = test::wait_for_stream(desktop, beta_id);
        test::require(beta_t2_sends == 1u && b2_stream &&
                          test::is_visible_stream_prefix(b2_stream->streaming_text(), kBetaTurn2Partial),
                      "non-admin beta streamed Turn 2 incorporating board content");
        test::enqueue_completion(host, "beta", kBetaTurn2Suffix, kBetaTurn2Full);
        test::require(desktop.pump_until([&] {
                          const auto* drv = server.drivers().session(beta_sid);
                          const auto* view = desktop.transcript(beta_id);
                          return drv && drv->open_turn == 0 && view && view->streaming_text().empty() &&
                                 view->committed_entries().size() == 4 &&
                                 view->committed_entries()[2].text == kBetaTurn2Prompt &&
                                 view->committed_entries()[3].text == kBetaTurn2Full;
                      }),
                      "non-admin beta settled Turn 2 cleanly");
        desktop.verify_render_clean();

        // Phase 3: Non-admin window attempts unauthorized prompt targeting admin alpha -> cleanly refused,
        // zero alpha spawns/corruption, zero stuck outbox rows; beta posts reply board entry read by alpha on Turn 2.
        const std::size_t spawns_before_unauth = host.spawned_specs().size();
        type_and_enter_raw(desktop, alpha, kUnauthorizedAlphaPrompt);
        desktop.pump(4);
        const auto* alpha_after_unauth = server.drivers().session(alpha_sid);
        test::require(alpha_unauth_sends == 0u &&
                          host.spawned_specs().size() == spawns_before_unauth &&
                          alpha_after_unauth && alpha_after_unauth->open_turn == 0 &&
                          alpha_after_unauth->transcript.size() == 2 &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "unauthorized prompt to admin alpha rejected cleanly with zero spawns, zero corruption, and 0 outbox rows");
        desktop.select(beta);
        desktop.verify_render_clean();

        {
            bus::BoardPostRequest req;
            req.author_ai = "beta";
            req.to_ai = "alpha";
            req.text = kBetaBoardReplyText;
            const auto rc = server.bus().board_post(req);
            test::require(rc.status.ok && !rc.id.empty(), "non-admin beta posted reply board entry for alpha");
            beta_reply_id = rc.id;
        }
        test::require(server.bus().board_read("alpha", beta_reply_id, read_note, fmt).ok &&
                          read_note.text == kBetaBoardReplyText,
                      "admin alpha read beta reply board entry cleanly");

        std::uint64_t alpha_turn2 = 0;
        test::require(server.drivers().submit_prompt(alpha_sid, kAlphaTurn2Prompt, &alpha_turn2, false).is_ok() &&
                          alpha_turn2 == 2u,
                      "admin alpha Turn 2 submitted cleanly");
        test::require(desktop.pump_until([&] {
                          const auto* snap = server.drivers().session(alpha_sid);
                          return alpha_t2_sends == 1u && snap && snap->open_turn == 0 &&
                                 snap->transcript.size() == 4 &&
                                 snap->transcript[3].text == kAlphaTurn2Full;
                      }),
                      "admin alpha Turn 2 settled cleanly on server");
        test::require(!server.store().get(sync::kKindSessionTranscript, alpha_sid).has_value(),
                      "admin alpha transcript remains unleaked after Turn 2");
        desktop.verify_render_clean();
    }

    // Phase 4: Full server + desktop reopen preserves all board entries and both AIs' transcripts verbatim
    // with zero driver spawns and zero replay.
    {
        const std::size_t spawns_before_reopen = host.spawned_specs().size();
        engine::UnifiedServerEngine server(config);
        const auto reopening = server.open();
        if (!reopening.ok()) throw std::runtime_error("reopen server: " + reopening.what);
        test::Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        test::require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                      "reopen kept alpha and beta session identities");
        desktop.select(beta);
        for (unsigned i = 0; i < 4; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }

        // Board entries and visibility rules preserved verbatim across reopen.
        bus::BoardNote note_out;
        std::string fmt;
        test::require(server.bus().board_read("beta", shared_id, note_out, fmt).ok &&
                          note_out.text == kAlphaBoardText,
                      "reopen preserved shared board note for beta");
        test::require(!server.bus().board_read("beta", private_id, note_out, fmt).ok,
                      "reopen preserved alpha private board note isolation from beta");
        test::require(server.bus().board_read("alpha", private_id, note_out, fmt).ok &&
                          note_out.text == kAlphaPrivateText,
                      "reopen preserved alpha private board note for alpha");
        test::require(server.bus().board_read("alpha", beta_reply_id, note_out, fmt).ok &&
                          note_out.text == kBetaBoardReplyText,
                      "reopen preserved beta reply board note for alpha");

        // Both AIs' transcripts preserved verbatim with zero spawns/replay.
        const auto* beta_view = desktop.transcript(beta_id);
        test::require(beta_view && beta_view->streaming_text().empty() &&
                          beta_view->committed_entries().size() == 4 &&
                          beta_view->committed_entries()[0].text == kBetaTurn1Prompt &&
                          beta_view->committed_entries()[1].text == kBetaTurn1Full &&
                          beta_view->committed_entries()[2].text == kBetaTurn2Prompt &&
                          beta_view->committed_entries()[3].text == kBetaTurn2Full,
                      "reopen preserved non-admin beta window transcript verbatim");

        const auto* alpha_snap = server.drivers().session(std::to_string(alpha_id));
        test::require(alpha_snap && alpha_snap->open_turn == 0 && alpha_snap->transcript.size() == 4 &&
                          alpha_snap->transcript[0].text == kAlphaTurn1Prompt &&
                          alpha_snap->transcript[1].text == kAlphaTurn1Full &&
                          alpha_snap->transcript[2].text == kAlphaTurn2Prompt &&
                          alpha_snap->transcript[3].text == kAlphaTurn2Full &&
                          !server.store().get(sync::kKindSessionTranscript, std::to_string(alpha_id)).has_value(),
                      "reopen preserved admin alpha durable transcript verbatim without leaking to non-admin window");

        test::require(alpha_t1_sends == 1u && alpha_t2_sends == 1u && alpha_unauth_sends == 0u &&
                          beta_t1_sends == 1u && beta_t2_sends == 1u &&
                          host.spawned_specs().size() == spawns_before_reopen &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "reopen had zero spawns, zero replay, and 0 pending outbox rows");
        desktop.verify_render_clean();
    }

    std::cout << "desktop board non-admin visibility: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_board_non_admin_visibility_and_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
