// The transcript a window holds, through the real desktop engine (port piece D1): a reply of 200 chunks is in the
// window at the next tick after each comes and costs its own size to send; Claude's tool lines, another AI's message, an
// answer and a compaction are the kinds and marks v1.0.80 has. A held clock and a mock harness; no sleep, no socket.
#include "desktop_test_harness.h"

#include <algorithm>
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
using nexus::app::test::make_text_delta;
using nexus::app::test::require;
using nexus::app::test::write_roster_fixtures;
using Kind = sync::SyncedTranscriptKind;

std::vector<sync::SyncedTranscriptEntry> entries_of(Desktop& desktop, std::uint64_t sid) {
    std::uint64_t open = 0;
    std::vector<sync::SyncedTranscriptEntry> out;
    require(sync::read_replicated_session_transcript(*desktop.window_sync(), sid, open, out), "the window reads it");
    return out;
}

// The bytes of every value the store wrote after `seq` that a window is sent.
std::uint64_t pushed_bytes(const store::Store& store, std::uint64_t seq) {
    std::vector<store::WatchEvent> events;
    require(store.poll_watches(seq, events).is_ok(), "the store's history reaches back");
    std::uint64_t n = 0;
    for (const auto& ev : events) {
        if (ev.kind.rfind("session_transcript", 0) == 0) n += ev.value.size() + ev.key.size();
    }
    return n;
}

void test_transcript(const char* repo_root) {
    Scratch state("nexus-transcript");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) -> std::vector<std::string> { return {}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8f4";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
    Desktop desktop(server, config);
    const auto alpha = desktop.tab("alpha");
    const auto beta = desktop.tab("beta");

    // 1. 200 chunks, each in the window after one step.
    desktop.type_and_submit(alpha, "write at length");
    const std::uint64_t from = server.store().seq();
    std::string said;
    for (int i = 0; i < 200; ++i) {
        const std::string chunk = "Sentence " + std::to_string(i) + " of the reply, plainly said. ";
        said += chunk;
        host.enqueue_stdout("alpha", make_text_delta(chunk));
        desktop.pump(2);    // one step publishes it, the next sends it (the server child does both in one)
        const auto now = entries_of(desktop, alpha.session_id);
        // The redactor may hold back the last few bytes until it knows they begin no secret.
        require(!now.empty() && now.back().kind == Kind::Ai && !now.back().sealed, "the reply grows in the window");
        const std::string& shown = now.back().text;
        require(said.compare(0, shown.size(), shown) == 0 && shown.size() + chunk.size() > said.size(),
                "each chunk is in the window at the next tick");
    }
    const std::uint64_t sent = pushed_bytes(server.store(), from);
    if (sent > said.size() + 200 * 300) {
        throw std::runtime_error("200 chunks of " + std::to_string(said.size()) + " bytes sent " + std::to_string(sent));
    }

    // 2. A tool line, then text again.
    host.enqueue_stdout("alpha", R"({"type":"assistant","parent_tool_use_id":null,"message":{"id":"m2","content":[{"type":"tool_use","id":"t","name":"Bash","input":{"command":"ls -la","description":"List"}}]}})");
    host.enqueue_stdout("alpha", R"({"type":"system","subtype":"status","status":"compacting"})");
    host.enqueue_stdout("alpha", R"({"type":"system","subtype":"status","status":null,"compact_result":"success"})");
    test::enqueue_completion(host, "alpha", "Done.", "Done.");
    desktop.pump();
    auto now = entries_of(desktop, alpha.session_id);
    require(now.size() == 5, "prompt, reply, tool, compaction, reply");
    require(now[0].kind == Kind::Person && now[1].text == said && now[1].sealed, "the whole reply is sealed");
    require(now[2].kind == Kind::Tool && now[2].text == "Bash: ls -la" && !now[2].peer, "the tool's line");
    require(now[3].kind == Kind::CommandNotice && now[3].compaction, "the compaction's entry");
    require(now[4].kind == Kind::Ai && now[4].text == "Done." && !now[4].continues, "a new block after it");
    require(desktop.window_sync()->list(sync::kKindSessionTranscriptGrowth).empty(), "no piece is left");

    // 3. An answer to the person's own command is marked.
    desktop.type_and_submit(alpha, "/info");
    now = entries_of(desktop, alpha.session_id);
    require(now.back().kind == Kind::CommandNotice && now.back().answer, "/info's answer is marked");

    // 4. A message from beta opens a turn: its own entry, as the person reads it, in the view that shows it.
    bus::SendRequest mail;
    mail.from_ai = "beta";
    mail.to = "alpha";
    mail.subject = "hand-off";
    mail.body = "the build is green";
    require(server.bus().send(mail).status.ok, "beta writes to alpha");
    desktop.pump();
    now = entries_of(desktop, alpha.session_id);
    require(std::none_of(now.begin(), now.end(), [](const auto& e) { return e.kind == Kind::Bus; }),
            "hide mode is not sent it");
    desktop.shell().set_hide_mode(false);
    require(desktop.pump_until([&] {
                now = entries_of(desktop, alpha.session_id);
                return !now.empty() && now.back().kind == Kind::Bus;
            }),
            "with hide mode off the window holds the message");
    require(now.back().text == "nexus/beta\nhand-off\n\nthe build is green" && now.back().peer,
            "its sender, then its subject and body, and no envelope");
    (void)beta;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_transcript(argv[1]);
        std::cout << "desktop transcript: 200 chunks, tool, compaction, answer, message: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
