// A prompt the person sends while an import holds the AIs (app/engine/import_hold.h) waits in the outbox. It is shown as one that
// waits, once, in the window that sent it and in one opened anew, over a restart of the server too; with the word it is given to
// the AI once, in the order sent, and is in the conversation once. So does one for an archived session they load meanwhile, and
// for a new one: each opens, and its words wait there; one whose close waits takes no more.
#include "desktop_test_harness.h"

#include "app/engine/import_hold.h"
#include "app/sync/picker_info.h"
#include "app/sync/session_action.h"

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

constexpr char kLoaded[] = "For the loaded one.";
constexpr char kNew[] = "For the new one.";
constexpr char kLate[] = "Behind its close.";

void other_conversations(const char* repo_root) {
    Scratch state("nexus-held-others");
    write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    bus::ManualClock clock;
    std::vector<std::string> given;
    PerSessionMockHost host([&](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find("\"role\":\"user\"") == std::string_view::npos) return {};
        given.emplace_back(line);
        return {R"({"type":"result","subtype":"success","is_error":false,"result":"ok"})"};
    });
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b82d";
    config.roster_selection_path = (state.path / "selection").string();
    config.composer_checkpoint_path = (state.path / "composers").string();
    config.clock_override = &clock;
    config.local_roster_window = true;
    config.driver_process_host_override = &host;

    std::unique_ptr<engine::UnifiedServerEngine> server;
    std::unique_ptr<Desktop> desktop;
    const auto open = [&] {
        desktop.reset();
        if (server) server->close();
        server = std::make_unique<engine::UnifiedServerEngine>(config);
        const auto st = server->open();
        if (!st.ok()) throw std::runtime_error("open: " + st.what);
        desktop = std::make_unique<Desktop>(*server, config);
        desktop->select(desktop->tab("alpha"));
    };
    const auto shown = [&] { return desktop->tab("alpha").session_id; };
    const auto has = [&](std::uint64_t sid) {
        const auto* all = desktop->shell().tab_sessions(desktop->tab("alpha").tab_id);
        return all != nullptr && std::find(all->begin(), all->end(), sid) != all->end();
    };
    const auto kept = [&] { require(desktop->window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written"); };
    const auto type = [&](const char* text, bool enter) {
        nexus::core::interface::Input in;
        in.kind = nexus::core::interface::InputKind::text;
        in.text = text;
        desktop->window().route_input(in);
        for (int i = 0; enter && i < 2; ++i) {      // Enter holds it, and Enter again sends it
            nexus::core::interface::Input key;
            key.kind = nexus::core::interface::InputKind::key_down;
            key.key_sym = 13;
            desktop->window().route_input(key);
        }
        kept();
    };
    const auto close = [&](std::uint64_t sid) {
        require(desktop->window().send_session_action(sync::kCmdSessionClose, sid).is_ok(), "ask for its close");
        kept();
        require(desktop->pump_until([&] { return desktop->window_sync()->pending_command_count() == 0; }), "it is answered");
    };
    const auto another = [&](const char* words) {
        const auto before = shown();
        require(desktop->window().new_session({}).is_ok(), "ask for a session");
        kept();
        require(desktop->pump_until([&] { return shown() != before && server->drivers().session(std::to_string(shown())) != nullptr; }), "it is made");
        const auto made = shown();
        desktop->type_and_submit(desktop->tab("alpha"), words);
        require(desktop->pump_until([&] { return said(*server, std::to_string(made), words) == 1; }), "it has some history");
        desktop->pump();
        close(made);
        require(desktop->pump_until([&] { return !has(made); }), "archived");
        return made;
    };

    open();
    const auto old = shown();
    const auto cut = another("cut words");
    const auto archived = another("early words");
    require(shown() == old, "the old one is in view");
    require(server->store().transact([&](store::Transaction& tx) {
        // The load the server was in when it went, which nobody has carried out.
        sync::PromptOutboxRecord row;
        row.enqueue_seq = 1;
        row.state = sync::PromptOutboxState::Dispatching;
        row.request_id = "cut";
        row.client_id = "window";
        row.client_epoch = row.cmd_seq = 1;
        row.session_id = std::to_string(cut);
        row.action = sync::kCmdSessionLoad;
        const auto put = tx.put(sync::kKindPromptOutbox, "p/0000000000000001:cut", sync::encode_prompt_outbox_record(row));
        return put.is_ok() ? tx.put(engine::kImportHoldKind, engine::kImportHoldKey, store::Bytes{'1'}) : put;
    }).is_ok(), "the hold");
    open();
    require(server->import_held() && shown() == old, "it is held, the old one in view");
    require(desktop->pump_until([&] { return has(cut); }), "a load cut short is done at the next open");
    const auto spawned = host.spawned_specs().size();
    const auto before = given.size();

    type("kept here", false);
    require(desktop->window().load_session(archived).is_ok(), "the archived one is picked");
    type(kLoaded, true);
    require(desktop->shell().draft_for_session(old).text == "kept here", "the old one's draft is as it was");
    require(desktop->pump_until([&] { return shown() == archived && waits(*desktop, archived) == std::vector<std::string>{kLoaded}; }), "it opens, its words waiting in it");
    require(!desktop->shell().transcript_for_session(archived).committed_entries().empty(), "with its history");
    require(waits(*desktop, old).empty(), "and none in the old one");

    require(desktop->shell().select_session(desktop->tab("alpha").tab_id, old, 0).is_ok(), "the old one again");
    desktop->pump();
    require(desktop->window().new_session("one").is_ok(), "a new one like it is asked for");
    type(kNew, true);
    require(desktop->pump_until([&] { return shown() != old && waits(*desktop, shown()) == std::vector<std::string>{kNew}; }), "it is made, its words waiting in it");
    const auto made = shown();
    const auto name = [&] { return sync::read_replicated_session_name(*desktop->window_sync(), made); };
    require(name() == "one", "with its name");
    type("/name two", true);
    require(desktop->pump_until([&] { return name() == "two"; }), "and another, given meanwhile");

    // Its close waits for the person's word: what is sent there after it is refused, and held in its prompt.
    close(archived);
    require(desktop->shell().select_session(desktop->tab("alpha").tab_id, archived, 0).is_ok(), "the one to be closed");
    type(kLate, true);
    require(desktop->pump_until([&] { return desktop->shell().draft_for_session(archived).held_text == kLate; }), "it is held");
    require(desktop->shell().select_session(desktop->tab("alpha").tab_id, made, 0).is_ok(), "the new one again");
    nexus::core::interface::Input up;       // a pick is an input, after which the window keeps what is in view
    up.kind = nexus::core::interface::InputKind::key_up;
    desktop->window().route_input(up);
    desktop->pump();
    kept();

    for (int i = 0; i < 2; ++i) {
        open();
        require(desktop->pump_until([&] {
            return waits(*desktop, archived) == std::vector<std::string>{kLoaded} && waits(*desktop, made) == std::vector<std::string>{kNew};
        }), "opened again, each waits where it was sent");
        require(waits(*desktop, old).empty(), "and none in the old one");
        if (shown() != made) std::cerr << "round " << i << ": " << shown() << " is in view, not " << made << '\n';
        require(shown() == made, "the one in view is the same");
        require(desktop->shell().draft_for_session(old).text == "kept here", "and the old draft");
        require(server->import_held() && host.spawned_specs().size() == spawned && given.size() == before, "nothing is started or given");
    }

    // The session it was made like cannot be started any more: that is nothing to the one that is there.
    auto unusable = server->drivers().session(std::to_string(old))->config;
    unusable.binary.clear();
    require(server->drivers().create_or_update_session(unusable).is_ok(), "the old one has no program");
    write_fixture(state.path / engine::kImportGoFile, "");
    const auto id = [](std::uint64_t sid) { return std::to_string(sid); };
    require(desktop->pump_until([&] { return said(*server, id(archived), kLoaded) == 1 && said(*server, id(made), kNew) == 1 && !has(archived); }, 200), "with the word each is given, and the close is done");
    desktop->pump(20);
    const auto count = [&](const char* text) {
        return std::count_if(given.begin() + static_cast<std::ptrdiff_t>(before), given.end(), [&](const auto& line) { return line.find(text) != std::string::npos; });
    };
    require(count(kLoaded) <= 1 && count(kNew) == 1 && count("Let's begin") == 1 && count(kLate) == 0 && count("kept here") == 0, "once each, the new one's opening too");
    require(said(*server, id(old), kLoaded) == 0 && said(*server, id(old), kNew) == 0 && desktop->shell().draft_for_session(old).text == "kept here", "and the old one has nothing of it");
    require(has(made) && name() == "two", "it is there, by the name it was given last");
    require(server->store().list("session_create_outbox").empty(), "no session is still to be made");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "usage: engine_desktop_import_held_prompt_test REPO_ROOT");
        run(argv[1]);
        other_conversations(argv[1]);
        std::cout << "engine_desktop_import_held_prompt_test: PASS\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "engine_desktop_import_held_prompt_test FAILED: " << e.what() << '\n';
        return 1;
    }
}
