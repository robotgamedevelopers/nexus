#include "desktop_test_harness.h"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::enqueue_completion;
using nexus::app::test::is_visible_stream_prefix;
using nexus::app::test::make_text_delta;
using nexus::app::test::require;
using nexus::app::test::wait_for_stream;
using nexus::app::test::write_roster_fixtures;

constexpr char kAlphaPrompt1[] = "Alpha, post board updates.";
constexpr char kAlphaPartial1[] = "Alpha board ";
constexpr char kAlphaTail1[] = "posted.";
constexpr char kAlphaAnswer1[] = "Alpha board posted.";

constexpr char kBetaPrompt1[] = "Beta, confirm claimed board item.";
constexpr char kBetaPartial1[] = "Beta item ";
constexpr char kBetaTail1[] = "claimed.";
constexpr char kBetaAnswer1[] = "Beta item claimed.";

constexpr char kSharedNoteText[] = "shared-board-item: release checklist open";
constexpr char kDirectedNoteText[] = "directed-board-item: beta review PR";
constexpr char kPrivateNoteText[] = "private-alpha-scratch-note";

void require_two_entry_turn(const Desktop& desktop,
                            std::uint64_t session_id,
                            std::string_view prompt,
                            std::string_view answer,
                            const char* context) {
    const auto* view = desktop.transcript(session_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 &&
                entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == prompt &&
                entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == answer,
            context);
}

void test_desktop_board_roundtrip(const char* repo_root) {
    Scratch state("nexus-board-rt");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_sends = 0;
    unsigned beta_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kAlphaPrompt1) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"alpha-board-1"}}})",
                make_text_delta(kAlphaPartial1),
            };
        }
        if (seat == "beta" && line.find(kBetaPrompt1) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"beta-board-1"}}})",
                make_text_delta(kBetaPartial1),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    clock.advance(1'700'000'000'000ULL);

    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7dd";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::string shared_id;
    std::string directed_id;
    std::string private_id;

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                "alpha and beta have distinct primary sessions");

        desktop.type_and_submit(alpha, kAlphaPrompt1);
        require(alpha_sends == 1 && host.spawned_specs().size() == 1,
                "alpha turn 1 launched alpha once");
        const auto* alpha_stream = wait_for_stream(desktop, alpha_id);
        require(alpha_stream && is_visible_stream_prefix(alpha_stream->streaming_text(), kAlphaPartial1),
                "alpha streamed partial turn 1 answer");
        enqueue_completion(host, "alpha", kAlphaTail1, kAlphaAnswer1);
        desktop.pump();
        require_two_entry_turn(desktop, alpha_id, kAlphaPrompt1, kAlphaAnswer1,
                               "alpha settled human turn 1 cleanly");

        {
            bus::BoardPostRequest shared_req;
            shared_req.author_ai = "alpha";
            shared_req.text = kSharedNoteText;
            const auto rc = server.bus().board_post(shared_req);
            require(rc.status.ok && !rc.id.empty(), "post shared board note succeeded");
            shared_id = rc.id;
        }
        {
            bus::BoardPostRequest dir_req;
            dir_req.author_ai = "alpha";
            dir_req.to_ai = "beta";
            dir_req.text = kDirectedNoteText;
            const auto rc = server.bus().board_post(dir_req);
            require(rc.status.ok && !rc.id.empty(), "post directed board note succeeded");
            directed_id = rc.id;
        }
        {
            bus::BoardPostRequest priv_req;
            priv_req.author_ai = "alpha";
            priv_req.to_ai = "alpha";
            priv_req.text = kPrivateNoteText;
            const auto rc = server.bus().board_post(priv_req);
            require(rc.status.ok && !rc.id.empty(), "post private board note succeeded");
            private_id = rc.id;
        }

        const std::string beta_board = server.bus().board("beta", false);
        require(beta_board.find(shared_id) != std::string::npos &&
                    beta_board.find(directed_id) != std::string::npos &&
                    beta_board.find(private_id) == std::string::npos,
                "beta board listing shows shared + directed and hides alpha private note");

        const std::string alpha_board = server.bus().board("alpha", false);
        require(alpha_board.find(shared_id) != std::string::npos &&
                    alpha_board.find(directed_id) != std::string::npos &&
                    alpha_board.find(private_id) != std::string::npos,
                "alpha board listing shows shared, posted-by-self directed, and own private note");

        bus::BoardNote note_out;
        std::string fmt;
        require(server.bus().board_read("beta", shared_id, note_out, fmt).ok &&
                    note_out.text == kSharedNoteText && note_out.taken_by.empty(),
                "beta reads shared note");
        require(server.bus().board_read("beta", directed_id, note_out, fmt).ok &&
                    note_out.text == kDirectedNoteText && note_out.taken_by.empty(),
                "beta reads directed note");
        require(!server.bus().board_read("beta", private_id, note_out, fmt).ok,
                "beta cannot read alpha private note");
        require(server.bus().board_read("alpha", private_id, note_out, fmt).ok &&
                    note_out.text == kPrivateNoteText,
                "alpha reads own private note");

        const auto take1 = server.bus().board_take("beta", directed_id);
        require(take1.status.ok && take1.note.id == directed_id &&
                    take1.note.taken_by == "beta" && take1.note.text == kDirectedNoteText,
                "beta took directed note cleanly");

        const auto take2_beta = server.bus().board_take("beta", directed_id);
        require(!take2_beta.status.ok && take2_beta.already_taken_by == "beta",
                "double-take by beta cleanly rejected with already_taken_by=beta");

        const auto take2_alpha = server.bus().board_take("alpha", directed_id);
        require(!take2_alpha.status.ok && take2_alpha.already_taken_by == "beta",
                "double-take by alpha cleanly rejected with already_taken_by=beta");

        const std::string beta_open_after = server.bus().board("beta", false);
        require(beta_open_after.find(shared_id) != std::string::npos &&
                    beta_open_after.find(directed_id) == std::string::npos,
                "open board listing hides taken directed note while keeping shared note open");
        require(server.bus().board_read("beta", directed_id, note_out, fmt).ok &&
                    note_out.taken_by == "beta" && note_out.text == kDirectedNoteText,
                "board_read after double-take preserved taken_by=beta without corruption");

        desktop.type_and_submit(beta, kBetaPrompt1);
        require(beta_sends == 1 && host.spawned_specs().size() == 2,
                "beta turn 1 launched beta once");
        const auto* beta_stream = wait_for_stream(desktop, beta_id);
        require(beta_stream && is_visible_stream_prefix(beta_stream->streaming_text(), kBetaPartial1),
                "beta streamed partial turn 1 answer");
        enqueue_completion(host, "beta", kBetaTail1, kBetaAnswer1);
        desktop.pump();
        require_two_entry_turn(desktop, beta_id, kBetaPrompt1, kBetaAnswer1,
                               "beta settled human turn 1 cleanly");
        require_two_entry_turn(desktop, alpha_id, kAlphaPrompt1, kAlphaAnswer1,
                               "alpha transcript stayed intact after board ops and beta turn 1");
    }

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                "reopened roster retained alpha and beta session identities");
        require_two_entry_turn(desktop, alpha_id, kAlphaPrompt1, kAlphaAnswer1,
                               "reopened alpha transcript persisted verbatim");
        require_two_entry_turn(desktop, beta_id, kBetaPrompt1, kBetaAnswer1,
                               "reopened beta transcript persisted verbatim");

        const std::string beta_open_reopened = server.bus().board("beta", false);
        require(beta_open_reopened.find(shared_id) != std::string::npos &&
                    beta_open_reopened.find(directed_id) == std::string::npos &&
                    beta_open_reopened.find(private_id) == std::string::npos,
                "reopened open board listing matches persisted open/taken/private state");

        bus::BoardNote note_out;
        std::string fmt;
        require(server.bus().board_read("beta", shared_id, note_out, fmt).ok &&
                    note_out.taken_by.empty() && note_out.text == kSharedNoteText,
                "reopened shared note stayed open verbatim");
        require(server.bus().board_read("beta", directed_id, note_out, fmt).ok &&
                    note_out.taken_by == "beta" && note_out.text == kDirectedNoteText,
                "reopened directed note stayed taken by beta verbatim");
        require(!server.bus().board_read("beta", private_id, note_out, fmt).ok,
                "reopened private note stayed hidden from beta");
        require(server.bus().board_read("alpha", private_id, note_out, fmt).ok &&
                    note_out.text == kPrivateNoteText,
                "reopened private note persisted verbatim for alpha");

        const auto reopen_double_take = server.bus().board_take("alpha", directed_id);
        require(!reopen_double_take.status.ok && reopen_double_take.already_taken_by == "beta",
                "reopened double-take on taken note still cleanly rejected");

        require(alpha_sends == 1 && beta_sends == 1 && host.spawned_specs().size() == 2,
                "reopen caused zero duplicate sends or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_desktop_board_roundtrip(argv[1]);
        std::cout << "desktop board post/read/take, concurrent composer turns, and reopen passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
