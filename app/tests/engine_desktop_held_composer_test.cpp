// Shipped v1 keyboard profile, including the cases in tests/window/test_input.cpp
// enterHoldsAndEmptyEnterSendsExactlyTheText and commandEnterSendsTheHeldAndTheDraft.
#include "desktop_test_harness.h"
#include "app/drivers/json.h"

#include <iostream>

namespace {

using namespace nexus::app;
using test::Desktop;
using test::require;
namespace ci = nexus::core::interface;

void type(Desktop& desk, const char* text) {
    ci::Input input;
    input.kind = ci::InputKind::text;
    input.text = text;
    desk.window().route_input(input);
}

void enter(Desktop& desk, std::uint32_t modifiers = 0, bool repeat = false) {
    ci::Input input;
    input.kind = ci::InputKind::key_down;
    input.key_sym = 13;
    input.modifiers = modifiers;
    input.repeated = repeat;
    desk.window().route_input(input);
}

void run(const char* root) {
    test::Scratch state("nexus-held-composer");
    test::write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true},{"name":"gamma","accounts":["fixture"],"admin":true}]})");

    // Decode the actual Claude input, so a duplicate send, wrong seat, or
    // changed paragraph boundary cannot be hidden by the window's rendering.
    using Sends = std::vector<std::pair<std::string, std::string>>;
    Sends sends;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        drivers::JsonValue envelope;
        require(drivers::parse_json(line, envelope).is_ok(), "driver wrote a malformed Claude frame");
        if (envelope.get_str("type") != "user") return {};
        const auto* message = envelope.get("message");
        require(message && message->get_str("content").has_value(), "Claude user frame missing prompt");
        sends.emplace_back(seat, *message->get_str("content"));
        return {
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"held"}}})",
            test::make_text_delta("Received")};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.composer_checkpoint_path = (state.path / "composers.bin").string();
    config.game_dir = root;
    config.day1_bridge_nova_clis = false;
    config.local_roster_window = true;
    config.hold_on_enter = true;
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open desktop server");

    const std::string paragraphs = "one\ntwo\n\nthree";
    {
        Desktop desk(server, config);
        const auto alpha = desk.tab("alpha");
        desk.select(alpha);
        type(desk, "one");
        enter(desk, ci::mod::shift);
        type(desk, "two");
        enter(desk);
        enter(desk, 0, true);  // A repeating key must never release the just-held line.
        type(desk, "three");
        enter(desk);
        require(desk.window_sync()->pending_command_count() == 0, "holding issued a server command");
        desk.pump();
        const auto& first = desk.shell().composer_drafts().at(alpha.session_id);
        require(first.text.empty() && first.held_text == paragraphs, "local paragraphs or line breaks changed");
        const auto* transcript = desk.transcript(alpha.session_id);
        require(!transcript || transcript->committed_entries().empty(), "held text appeared as submitted");

        const auto beta = desk.tab("beta");
        desk.select(beta);
        type(desk, "/tmp/notes");
        enter(desk);
        type(desk, "last");
        desk.pump();
        const auto& second = desk.shell().composer_drafts().at(beta.session_id);
        require(second.held_text == "/tmp/notes" && second.text == "last", "path-like text must be held");
        require(sends.empty() && host.spawned_specs().empty(), "a local hold reached a driver");
        desk.verify_render_clean();
    }

    // Cold window reopen, without a swap handover. Each tab owns its held
    // paragraphs separately from any text still being edited.
    {
        Desktop desk(server, config);
        const auto alpha = desk.tab("alpha");
        const auto beta = desk.tab("beta");
        desk.select(alpha);
        require(desk.shell().composer_drafts().at(alpha.session_id).held_text == paragraphs &&
                desk.shell().composer_drafts().at(beta.session_id).held_text == "/tmp/notes" &&
                desk.shell().composer_drafts().at(beta.session_id).text == "last" && sends.empty(),
                "window reopen lost held text, lost a draft, or dispatched a turn");

        auto expect_release = [&](const window::TabState& tab, const std::string& prompt, std::size_t count) {
            require(desk.pump_until([&] {
                const auto& draft = desk.shell().composer_drafts().at(tab.session_id);
                return sends.size() == count && draft.held_text.empty() && draft.text.empty();
            }), "release must reach the driver once and clear the submitted composer");
            require(sends.back().first == tab.title && sends.back().second == prompt, "wrong seat or prompt");
            test::enqueue_completion(host, tab.title, "", "Received");
            require(desk.pump_until([&] {
                const auto* view = desk.transcript(tab.session_id);
                if (!view || !view->streaming_text().empty()) return false;
                const auto& entries = view->committed_entries();
                return entries.size() == 2 && entries[0].kind == window::TranscriptEntryKind::Person &&
                       entries[0].text == prompt && entries[1].text == "Received";
            }), "one release must produce one complete transcript turn");
        };

        enter(desk);
        expect_release(alpha, paragraphs, 1);
        desk.select(beta);
        enter(desk, ci::mod::super);
        expect_release(beta, "/tmp/notes\n\nlast", 2);

        // A command acts immediately without releasing unrelated local text.
        type(desk, "still local");
        enter(desk);
        type(desk, "/info");
        enter(desk);
        require(desk.pump_until([&] {
            const auto* view = desk.transcript(beta.session_id);
            return view && view->committed_entries().size() == 3 &&
                   view->committed_entries().back().kind == window::TranscriptEntryKind::Notice &&
                   view->committed_entries().back().text.find("beta") != std::string::npos;
        }), "a slash command should run separately from the held message");
        const auto& remaining = desk.shell().composer_drafts().at(beta.session_id);
        require(remaining.held_text == "still local" && remaining.text.empty() && sends.size() == 2,
                "slash command consumed or submitted local text");
        const auto gamma = desk.tab("gamma");
        desk.select(gamma);
        type(desk, "send immediately");
        enter(desk, ci::mod::super | ci::mod::shift);
        expect_release(gamma, "send immediately", 3);
        desk.verify_render_clean();
    }

    Desktop reopened(server, config);
    const auto& drafts = reopened.shell().composer_drafts();
    const auto first = drafts.find(reopened.tab("alpha").session_id);
    require(first == drafts.end() || (first->second.held_text.empty() && first->second.text.empty()),
            "previously submitted paragraphs returned on reopen");
    const auto& second = drafts.at(reopened.tab("beta").session_id);
    require(second.held_text == "still local" && second.text.empty() && sends.size() == 3,
            "only unsent text should survive the second reopen");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        run(argv[1]);
        std::cout << "held desktop composer passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
