// A prompt the person sends while an import holds the AIs (app/engine/import_hold.h) waits in the outbox. It is shown as one that
// waits, once, in the window that sent it and in one opened anew, over a restart of the server too; with the word it is given to
// the AI once, in the order sent, and is in the conversation once.
#include "desktop_test_harness.h"

#include "app/engine/import_hold.h"

#include <algorithm>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kFirst[] = "Water the beans before noon.";
constexpr char kSecond[] = "Then look at the hedge.";

// The prompts the window's own copy of the server's state says wait.
std::vector<std::string> waits(Desktop& desktop, std::uint64_t session) {
    std::vector<std::string> out;
    const auto* sync = desktop.window().window_sync();
    const auto rec = sync->get(sync::kKindSessionPromptQueue, std::to_string(session));
    require(!rec || sync::decode_session_prompt_queue(rec->value, out), "the queue's record reads");
    return out;
}

std::size_t said(engine::UnifiedServerEngine& server, const std::string& session, const std::string& text) {
    const auto& all = server.drivers().session(session)->transcript;
    return static_cast<std::size_t>(std::count_if(all.begin(), all.end(), [&](const auto& item) { return item.text == text; }));
}

void run(const char* repo_root) {
    Scratch state("nexus-held-prompt");
    write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    bus::ManualClock clock;
    std::vector<std::string> sent;
    PerSessionMockHost host([&](const std::string&, std::string_view line) -> std::vector<std::string> {
        for (const char* text : {kFirst, kSecond}) {
            if (line.find(text) == std::string_view::npos) continue;
            sent.push_back(text);
            return {R"({"type":"result","subtype":"success","is_error":false,"result":"ok"})"};
        }
        return {};
    });
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b82c";
    config.clock_override = &clock;
    config.local_roster_window = true;
    config.driver_process_host_override = &host;

    std::unique_ptr<engine::UnifiedServerEngine> server;
    std::unique_ptr<Desktop> desktop;
    const auto open = [&](bool anew) {
        desktop.reset();
        if (anew) {
            if (server) server->close();
            server = std::make_unique<engine::UnifiedServerEngine>(config);
            const auto st = server->open();
            if (!st.ok()) throw std::runtime_error("open: " + st.what);
        }
        desktop = std::make_unique<Desktop>(*server, config);
    };
    open(true);
    require(server->store().transact([](store::Transaction& tx) {
        return tx.put(engine::kImportHoldKind, engine::kImportHoldKey, store::Bytes{'1'});
    }).is_ok(), "the hold");
    open(true);
    require(server->import_held(), "it is held");

    const auto alpha = desktop->tab("alpha");
    const std::string id = std::to_string(alpha.session_id);
    const std::vector<std::string> both{kFirst, kSecond};
    desktop->type_and_submit(alpha, kFirst);
    require(desktop->pump_until([&] { return waits(*desktop, alpha.session_id) == std::vector<std::string>{kFirst}; }), "it is shown as it waits");
    desktop->type_and_submit(alpha, kSecond);
    require(desktop->pump_until([&] { return waits(*desktop, alpha.session_id) == both; }), "and the second behind it");
    const auto heard = sync::read_prompts_applied(*desktop->window().window_sync(), alpha.session_id);
    require(heard != 0, "the window that sent them hears that they are shown, and shows its own no more");
    desktop->verify_render_clean();

    for (const bool anew : {false, true, false}) {      // the window alone, the server too, the window again
        open(anew);
        require(desktop->pump_until([&] { return waits(*desktop, alpha.session_id) == both; }), "a window opened again shows both, once each");
        require(sync::read_prompts_applied(*desktop->window().window_sync(), alpha.session_id) == heard, "and has heard as much");
        require(server->import_held() && host.spawned_specs().empty() && sent.empty(), "nothing is given to the AI");
        require(said(*server, id, kFirst) == 0, "and it is not in the conversation yet");
    }

    write_fixture(state.path / engine::kImportGoFile, "");
    require(desktop->pump_until([&] { return sent.size() == 2 && waits(*desktop, alpha.session_id).empty(); }, 200), "with the word they are given, and wait no more");
    desktop->pump(20);
    require(sent == both, "each once, in the order sent");
    require(said(*server, id, kFirst) == 1 && said(*server, id, kSecond) == 1, "each is in the conversation once");
    require(sync::read_prompts_applied(*desktop->window().window_sync(), alpha.session_id) == heard, "what was heard never goes back");
    open(false);
    desktop->pump(20);
    require(waits(*desktop, alpha.session_id).empty() && sent == both, "and a window opened then shows none that waits");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "usage: engine_desktop_import_held_prompt_test REPO_ROOT");
        run(argv[1]);
        std::cout << "engine_desktop_import_held_prompt_test: PASS\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "engine_desktop_import_held_prompt_test FAILED: " << e.what() << '\n';
        return 1;
    }
}
