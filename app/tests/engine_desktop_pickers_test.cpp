// The pickers in the whole desktop window (roadmap rows 4.7 and 4.15; v1.0.80 src/view.cpp selectorAction,
// openArchivedSessions, openAccountDialog): real ServerSync, WindowSync, WindowShell, the game's own scripts and the Prax
// painter, a held frame clock. Their keys and their commands open them with the server's facts; the keys light a row, pick
// and leave; what a pick asks of the server is what goes there; the draft comes back as it was; nothing typed reaches the
// prompt under one; the tab strip stays the person's, but under the accounts; and an open one that nothing touches calls no
// Starlark.
//
// But for the last, which is closed and loaded for real, the catalog and the archived sessions are made up, put in the server's store as its own records (app/sync/picker_info.h).
#include "desktop_test_harness.h"

#include "app/engine/window_host.h"
#include "app/engine/window_state.h"
#include "app/sync/ai_info.h"
#include "app/sync/picker_info.h"
#include "app/sync/session_action.h"
#include "app/sync/session_info.h"
#include "app/window_prax/prax_painter.h"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace ci = nexus::core::interface;

#if defined(__APPLE__)
constexpr std::uint32_t kCommand = ci::mod::super;
#else
constexpr std::uint32_t kCommand = ci::mod::alt;
#endif
constexpr std::uint32_t kUp = 0xFF52, kDown = 0xFF54, kEnter = 0xFF0D, kEscape = 0xFF1B;

double g_now = 0.0;

void put(store::Store& store, const char* kind, const std::string& key, const store::Bytes& value) {
    require(store.transact([&](store::Transaction& tx) { return tx.put(kind, key, value); }).is_ok(), "a record is written");
}

void test_pickers(const char* repo_root) {
    Scratch state("nexus-pickers");
    write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture","second"],"default":"fixture","admin":true},)"
        R"({"name":"beta","accounts":["fixture"]}]})");
    write_fixture(state.path / "nexus-config" / "accounts.json",
                  R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"},)"
                  R"({"name":"second","provider":"claude","billing":"subscription"}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b851";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.frame_time_override = [](std::uint64_t) {
        return engine::AnimationClock::Clock::time_point{} +
               std::chrono::duration_cast<engine::AnimationClock::Clock::duration>(std::chrono::duration<double>(g_now));
    };
    config.window_painter = window_prax::make_prax_painter();
    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
    Desktop desktop(server, config);
    auto& shell = desktop.shell();
    auto& window = desktop.window();
    const auto alpha = desktop.tab("alpha");
    const auto beta = desktop.tab("beta");
    desktop.select(alpha);
    const auto sid = alpha.session_id;

    const auto key = [&](std::uint32_t sym, std::uint32_t held = 0) {
        ci::Input down;
        down.kind = ci::InputKind::key_down;
        down.key_sym = sym;
        down.modifiers = held;
        window.route_input(down);
        ci::Input up = down;
        up.kind = ci::InputKind::key_up;
        window.route_input(up);
    };
    const auto type = [&](const std::string& text) {
        ci::Input e;
        e.kind = ci::InputKind::text;
        e.text = text;
        window.route_input(e);
    };
    const auto kind = [&] { return shell.picker() == nullptr ? std::string() : shell.picker()->kind; };
    const auto draft = [&]() -> const std::string& { return shell.draft_for_session(sid).text; };
    const auto info = [&] { return sync::read_replicated_session_info(*desktop.window_sync(), sid); };
    // Everything on its way to the server and back.
    const auto settle = [&] {
        for (int round = 0; round < 8; ++round) {
            require(window.flush_composer_checkpoint_for_test().ok(), "the checkpoint is written");
            desktop.pump(2);
        }
    };

    const auto said_in = [&](std::uint64_t session, const std::string& part) {
        // What the window says for itself, or an entry of the conversation.
        if (shell.problem_lines().of(session).find(part) != std::string::npos) return true;
        const auto* entries = desktop.transcript(session);
        if (entries == nullptr) return false;
        for (const auto& e : entries->committed_entries())
            if (e.text.find(part) != std::string::npos) return true;
        return false;
    };

    const auto said = [&](const std::string& part) { return said_in(sid, part); };

    // The server's facts.
    require(desktop.pump_until([&] { return info().has_value(); }), "the session's facts are here");
    sync::ModelCatalogRecord catalog;
    catalog.harness = info()->harness;
    catalog.account = info()->account;
    catalog.models = {{"fast", "", "", "", "", {"low", "high"}}, {"deep", "", "", "", "medium", {"low", "medium", "high"}}};
    put(server.store(), sync::kKindModelCatalog, sync::model_catalog_key(catalog.harness, catalog.account),
        sync::encode_model_catalog_record(catalog));
    for (const std::uint64_t id : {sid + 5000, sid + 6000}) {
        put(server.store(), sync::kKindArchivedSession, std::to_string(id),
            sync::encode_archived_session_record({id, "alpha", id == sid + 5000 ? "notes" : "tidy up"}));
    }
    require(desktop.pump_until([&] {
                return sync::read_replicated_archived_sessions(*desktop.window_sync(), "alpha").size() == 2 &&
                       sync::read_replicated_model_catalog(*desktop.window_sync(), catalog.harness, catalog.account).has_value() &&
                       !sync::read_replicated_ai_infos(*desktop.window_sync()).empty();
            }), "and what the pickers list");

    // The model, by its key: the draft stays, and comes back.
    type("half a thought");
    key('m', kCommand);
    require(kind() == "model" && shell.is_prompt_suppressed() && draft() == "half a thought", "Command-M opens the models");
    key('x');   // before any frame of it
    type("x");
    require(draft() == "half a thought" && kind() == "model", "nothing typed reaches the prompt");
    const auto* window_host = window.window_host();
    desktop.render_once();
    const auto frames = window_host->frame_calls(), events = window_host->event_calls();
    for (int tick = 0; tick < 100; ++tick) {
        g_now += 1.0 / 60.0;
        desktop.render_once();
    }
    require(window_host->frame_calls() == frames && window_host->event_calls() == events,
            "an open picker that nothing touches calls no Starlark over 100 ticks");
    key(kDown);
    if (shell.picker() == nullptr || shell.picker()->value != "deep") {
        throw std::runtime_error("Down lights the next: " + engine::window_state_json({shell, desktop.window_sync(), 640, 360}));
    }
    key('m', kCommand);
    require(shell.picker()->value == "fast", "and its own key the one after, round the end");
    key(kUp);
    key(kEnter);
    require(kind().empty() && draft() == "half a thought" && !shell.is_prompt_suppressed(), "Enter picks it, the draft as it was");
    settle();
    require(info()->model == "deep", "and the server has it");

    // The effort, by its command, which leaves the prompt; its rows are the model's own.
    shell.draft_for_session(sid) = {};
    type("/effort");
    key(kEnter);
    require(kind() == "effort" && draft().empty(), "/effort opens the efforts, and is no draft any more");
    key(kDown);
    require(shell.picker()->value == "high", "from the model's default, the one below");
    key(kEscape);
    settle();
    require(kind().empty() && info()->effort.empty(), "Escape changes nothing");
    key('e', kCommand);
    key(kUp);
    key(kEnter);
    settle();
    require(info()->effort == "low", "a pick does");
    key(kUp);
    require(draft().empty(), "a pick is no command the person typed: Up brings none back");

    // The archived sessions, by their key and by their command.
    key('l', kCommand);
    require(kind() == "load", "Command-L lists the archived sessions");
    key(kEscape);
    type("/load");
    key(kEnter);
    require(kind() == "load" && draft().empty(), "and so does /load");
    key(kDown);
    require(shell.picker()->value == std::to_string(sid + 5000), "newest first");
    put(server.store(), sync::kKindArchivedSession, std::to_string(sid + 7000),
        sync::encode_archived_session_record({sid + 7000, "alpha", "one more"}));
    require(desktop.pump_until([&] { return sync::read_replicated_archived_sessions(*desktop.window_sync(), "alpha").size() == 3; }),
            "one more is archived meanwhile");
    require(engine::window_state_json({shell, desktop.window_sync(), 640, 360}).find("one more") == std::string::npos,
            "the list stands as it opened");
    // A made-up session the server does not have: that it was asked, and said no, is what is seen here.
    const auto on_their_way = desktop.window_sync()->pending_command_count();
    key(kEnter);
    require(kind().empty() && desktop.window_sync()->pending_command_count() == on_their_way + 1, "Enter asks for it");
    // The answer comes with another tab in front.
    require(shell.select_tab(beta.tab_id, g_now).is_ok(), "beta");
    settle();
    require(said("The session was not loaded: ") && !said_in(beta.session_id, "not loaded"),
            "what the server declines is said in the conversation it was asked in, and in no other");
    desktop.select(alpha);
    key(kUp);
    require(draft() == "/load", "Up brings /load back");
    shell.draft_for_session(sid) = {};

    // The accounts, by their command, which Up brings back; and a name that is none of them stays typed.
    type("/account nobody");
    key(kEnter);
    require(draft() == "/account nobody" && kind().empty(), "a wrong name stays, to be put right");
    shell.draft_for_session(sid) = {};
    type("/account");
    key(kEnter);
    require(kind() == "account" && draft().empty(), "/account opens the accounts");
    key('2', kCommand);
    require(shell.tab_strip().active_tab_id() == alpha.tab_id && kind() == "account", "over the tabs too: a tab's key does nothing");
    key(kEscape);
    require(kind().empty(), "Escape closes it");
    key(kUp);
    require(draft() == "/account", "Up brings the command back");
    shell.draft_for_session(sid) = {};
    type("/account");
    key(kEnter);
    key(kDown);
    require(shell.picker() != nullptr && shell.picker()->value == "second", "the other account is lit");
    key(kEnter);
    require(kind().empty(), "and picked");
    settle();
    require(desktop.pump_until([&] { return info() && info()->account == "second"; }), "the session is on it");
    require(said("Switched to second") && !said("The account was not changed: "), "and the conversation says so");

    // The strip is the person's over the other pickers, and a picker goes with its tab.
    const auto& tabs = shell.tab_strip().tabs();
    std::size_t place = 0;
    while (place < tabs.size() && tabs[place].tab_id != beta.tab_id) ++place;
    key('m', kCommand);
    desktop.render_once();
    key(static_cast<std::uint32_t>('1' + place), kCommand);
    require(shell.tab_strip().active_tab_id() == beta.tab_id && kind().empty(), "a tab's key selects it, and the picker goes");
    require(shell.select_tab(alpha.tab_id, g_now).is_ok(), "back");
    desktop.render_once();
    require(kind().empty(), "and does not come back");

    // A session really closed, and loaded again from the list: the tab in front shows it, its conversation with it.
    require(window.send_session_action(sync::kCmdSessionClose, sid).is_ok(), "alpha's session is closed");
    const auto front = [&] { return shell.tab_strip().active_tab()->session_id; };
    settle();
    require(desktop.pump_until([&] { return front() != sid; }), "a fresh one stands in its place");
    require(desktop.pump_until([&] {
                const auto listed = sync::read_replicated_archived_sessions(*desktop.window_sync(), "alpha");
                return listed.size() == 1 && listed.front().session_id == sid;
            }), "and it is on the list, alone");
    key('l', kCommand);
    key(kEnter);
    require(kind().empty(), "picked");
    settle();
    require(desktop.pump_until([&] { return front() == sid; }), "it is in front");
    require(said("Switched to second") && info() && info()->account == "second", "as it was when it was closed");
    require(sync::read_replicated_archived_sessions(*desktop.window_sync(), "alpha").empty(), "and off the list");

    // A locked window shows none.
    key('m', kCommand);
    shell.client_lock() = window::ClientLock(60.0, true);
    desktop.render_once();
    require(kind().empty(), "locked, there is none");
    shell.client_lock() = window::ClientLock(600.0, false);
    desktop.render_once();
    require(kind() == "model", "unlocked, it is there as it was, as in v1.0.80");
    server.close();
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "usage: engine_desktop_pickers_test <repo root>");
        test_pickers(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "engine_desktop_pickers_test: " << e.what() << '\n';
        return 1;
    }
    std::cout << "engine_desktop_pickers_test: all checks passed\n";
    return 0;
}
