// Swap row t-sp-window-data, part 3: the window's Starlark reads any synced fact live. A view calls
// `sync_facts(kind, key = "")` and gets the records of that kind its window's sync holds, each as facts
// (numbers, flags, names, lists; no words made in C++). A script edited while nexus runs sees new facts on
// its next call, and a fact that changes on the server is seen with no script change and no restart.
#include "desktop_test_harness.h"
#include "app/sync/dashboards.h"
#include "app/sync/session_info.h"
#include "app/engine/ui_layer_store.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace fs = std::filesystem;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::require;
using nexus::app::test::write_fixture;
using nexus::app::test::write_roster_fixtures;

constexpr char kProbe[] = "scripts/views/facts_probe.star";

void put(store::Store& store, const char* kind, std::uint64_t sid, const store::Bytes& value) {
    auto tx = store.begin();
    require(tx->put(kind, std::to_string(sid), value).is_ok(), "put record");
    require(tx->commit().is_ok(), "commit record");
}

sync::SessionMeter meter(std::uint64_t sid, std::uint64_t input) {
    sync::SessionMeter m;
    m.session_id = sid;
    m.harness = "claude";
    m.account = "fixture";
    m.model = "model-a";
    m.context_used = 41000;
    m.context_size = 200000;
    m.input_tokens = input;
    m.output_tokens = 340;
    m.has_cost = true;
    m.cost_ten_thousandths = 125;
    return m;
}

void write_probe(const fs::path& file, std::string_view body, int bump_seconds) {
    const bool existed = fs::exists(file);
    const auto before = existed ? fs::last_write_time(file) : fs::file_time_type{};
    write_fixture(file, body);
    if (existed) fs::last_write_time(file, before + std::chrono::seconds(bump_seconds));
}

std::string call(Desktop& desktop, const char* fn) {
    const auto result = desktop.window().call_view(kProbe, fn);
    if (!result.ok) throw std::runtime_error(std::string(fn) + " failed: " + result.error);
    return result.result_json;
}

bool has(const std::string& json, std::string_view needle) {
    return json.find(needle) != std::string::npos;
}

void test_sync_facts_live(const char* repo_root) {
    Scratch state("nexus-sync-facts");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");
    const fs::path game = state.path / "game-copy";
    fs::create_directories(game);
    fs::copy(fs::path(repo_root) / "scripts", game / "scripts", fs::copy_options::recursive);
    const fs::path probe = game / kProbe;
    write_probe(probe,
                "def meters():\n"
                "    return sync_facts(\"session_meter\")\n"
                "def raw_kind():\n"
                "    return sync_facts(\"session_waits\")\n"
                "def driver_kind():\n"
                "    return sync_facts(\"driver_session\")\n",
                0);

    PerSessionMockHost host([](const std::string&, std::string_view) -> std::vector<std::string> { return {}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = game.string();
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8f3";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
    Desktop desktop(server, config);
    const std::uint64_t alpha = desktop.tab("alpha").session_id;
    const std::uint64_t beta = desktop.tab("beta").session_id;
    require(alpha != 0 && beta != 0 && alpha != beta, "alpha and beta have distinct sessions");
    const std::string alpha_key = "\"key\":\"" + std::to_string(alpha) + "\"";

    // 1. Nothing yet: an empty list, not an error.
    require(call(desktop, "meters") == "[]", "no meter facts before the server has any");

    // 2. The server's meter reaches the window, and the script reads it as numbers.
    put(server.store(), sync::kKindSessionMeter, alpha, sync::encode_session_meter_record(meter(alpha, 1200)));
    require(desktop.pump_until([&] { return has(call(desktop, "meters"), "\"input_tokens\":1200"); }),
            "the script read alpha's meter");
    const std::string first = call(desktop, "meters");
    require(has(first, alpha_key) && has(first, "\"cost_ten_thousandths\":125") &&
                has(first, "\"context_size\":200000") && has(first, "\"harness\":\"claude\""),
            "every meter field is a fact the script can read");

    // 3. The fact changes on the server: the same script, unchanged, sees it.
    put(server.store(), sync::kKindSessionMeter, alpha, sync::encode_session_meter_record(meter(alpha, 1300)));
    require(desktop.pump_until([&] { return has(call(desktop, "meters"), "\"input_tokens\":1300"); }),
            "a changed fact is seen with no script change");

    // 4. The script is edited while nexus runs: it reads another kind, by key, and computes from facts.
    sync::SessionAgentsRecord agents;
    agents.session_id = alpha;
    agents.harness = "claude";
    agents.child_count = 2;
    agents.total_agents = 3;
    agents.children = {{"survey the store", "", ""}, {"survey the sync", "", ""}};
    put(server.store(), sync::kKindSessionAgents, alpha, sync::encode_session_agents_record(agents));
    write_probe(probe,
                "def meters():\n"
                "    return [r[\"facts\"][\"child_count\"] for r in sync_facts(\"session_agents\", key = \"" +
                    std::to_string(alpha) + "\")]\n"
                "def labels():\n"
                "    return [c[\"label\"] for r in sync_facts(\"session_agents\") for c in r[\"facts\"][\"children\"]]\n"
                "def beta_agents():\n"
                "    return sync_facts(\"session_agents\", key = \"" + std::to_string(beta) + "\")\n"
                "def raw_kind():\n"
                "    return sync_facts(\"session_waits\")\n"
                "def driver_kind():\n"
                "    return sync_facts(\"driver_session\")\n"
                "def layer_kind():\n"
                "    return sync_facts(\"client.ui_layer\")\n"
                "def names():\n"
                "    return sync_facts(\"session_name\")\n"
                "def statuses():\n"
                "    return sync_facts(\"session_status\")\n"
                "def limits():\n"
                "    return [r[\"facts\"][\"owner\"] + \"/\" + r[\"facts\"][\"account\"] + \"/\" + r[\"facts\"][\"model\"] for r in sync_facts(\"session_limit\")]\n"
                "def credits():\n"
                "    return [str(r[\"facts\"][\"out\"]) + \"/\" + str(r[\"facts\"][\"reset_at\"]) + \"/\" + r[\"facts\"][\"account\"] for r in sync_facts(\"session_credits\")]\n"
                "def dashboards():\n"
                "    return [d[\"name\"] + \"@\" + d[\"url\"] for r in sync_facts(\"dashboards\") for d in r[\"facts\"][\"dashboards\"]]\n"
                "def infos():\n"
                "    return [r[\"facts\"][\"ai\"] + \"/\" + r[\"facts\"][\"model\"] for r in sync_facts(\"session_info\")]\n",
                2);
    bool changed = false;
    const auto reload = desktop.window().reload_starlark_if_changed(&changed);
    require(changed && reload.ok, "the edited script loaded with no restart");
    require(desktop.pump_until([&] { return call(desktop, "meters") == "[2]"; }),
            "the edited script reads the agents by key");
    require(has(call(desktop, "labels"), "survey the store") && has(call(desktop, "labels"), "survey the sync"),
            "the children's labels are facts the script reads");
    require(call(desktop, "beta_agents") == "[]", "a key the window holds nothing for is an empty list");

    // 5. Only facts of the kinds sync_facts decodes: raw records are refused, and so is a kind this window
    //    does hold but that is not a fact (its own settings layer).
    {
        auto tx = server.store().begin();
        require(tx->put(engine::ui_layer_store::kLayerKind, engine::ui_layer_store::kLayerKey, store::Bytes{'{', '}'}).is_ok(),
                "put the window layer");
        require(tx->commit().is_ok(), "commit the window layer");
    }
    require(desktop.pump_until([&] {
                return desktop.window_sync()
                    ->get(engine::ui_layer_store::kLayerKind, engine::ui_layer_store::kLayerKey)
                    .has_value();
            }),
            "the local window holds its settings layer");
    for (const char* fn : {"raw_kind", "driver_kind", "layer_kind"}) {
        const auto refused = desktop.window().call_view(kProbe, fn);
        require(!refused.ok && has(refused.error, "no facts for kind"), "a raw record kind is refused");
    }

    // 6. One record whose text is not UTF-8 is left out; the call still answers with the good ones.
    put(server.store(), sync::kKindSessionName, alpha, store::Bytes{'S', 'u', 'r', 'v', 'e', 'y'});
    put(server.store(), sync::kKindSessionName, beta, store::Bytes{'b', 0xff, 0xfe, 'd'});
    require(desktop.pump_until([&] {
                return desktop.window_sync()->get(sync::kKindSessionName, std::to_string(beta)).has_value();
            }),
            "the window holds both names, one of them not UTF-8");
    const std::string named = call(desktop, "names");
    require(has(named, "\"name\":\"Survey\"") && !has(named, "\"key\":\"" + std::to_string(beta) + "\""),
            "the good record is read and the bad one left out, with no error");

    // 7. A status carries its error code as a fact and never the C++ sentence.
    sync::SessionStatusRecord status;
    status.session_id = std::to_string(alpha);
    status.has_terminal_error = true;
    status.error_code = "dispatch_failed";
    status.error_message = "a sentence made in C++";
    put(server.store(), sync::kKindSessionStatus, alpha, sync::encode_session_status_record(status));
    require(desktop.pump_until([&] { return has(call(desktop, "statuses"), "dispatch_failed"); }),
            "the status's error code reaches the script");
    require(!has(call(desktop, "statuses"), "error_message") && !has(call(desktop, "statuses"), "sentence made"),
            "no C++ sentence reaches the script");

    // While the window is locked a script reads nothing at all, whatever it asks: not the lock's own view either.
    {
        const auto open = desktop.shell().client_lock();
        desktop.shell().client_lock() = window::ClientLock(60.0, true);
        for (const char* fn : {"names", "statuses"}) {
            require(call(desktop, fn) == "[]", "locked, a script reads no fact");
        }
        desktop.shell().client_lock() = open;
        require(has(call(desktop, "names"), "Survey"), "and reads them again once it is unlocked");
    }

    // 8. What a session is reaches a script too.
    sync::SessionInfoRecord info;
    info.session_id = alpha;
    info.ai = "alpha";
    info.harness = "claude";
    info.model = "model-a";
    put(server.store(), sync::kKindSessionInfo, alpha, sync::encode_session_info_record(info));
    require(desktop.pump_until([&] { return has(call(desktop, "infos"), "alpha/model-a"); }),
            "the script reads the session's AI and model");

    // 9. Whether the AI is out of credits, when they come back and on which account.
    put(server.store(), sync::kKindSessionCredits, alpha,
        sync::encode_session_credits_record({alpha, true, 1800000000u, "main"}));
    require(desktop.pump_until([&] { return has(call(desktop, "credits"), "True/1800000000/main"); }),
            "the script reads the credits facts");
    put(server.store(), sync::kKindSessionLimit, alpha, sync::encode_session_limit_record({alpha, 9, "main", "spare", "opus"}));
    require(desktop.pump_until([&] { return has(call(desktop, "limits"), "main/spare/opus"); }),
            "the script reads the limit choice");

    // 10. The server's dashboards, in order.
    {
        auto tx = server.store().begin();
        require(tx->put(sync::kKindDashboards, sync::kDashboardsKey,
                        sync::encode_dashboards_record({{"Sprint", "https://sprint.example.test/board", "sprint"},
                                                        {"Fleet", "http://fleet.example.test:8080/", ""}}))
                    .is_ok(),
                "put the dashboards");
        require(tx->commit().is_ok(), "commit the dashboards");
    }
    require(desktop.pump_until([&] {
                const std::string d = call(desktop, "dashboards");
                const auto sprint = d.find("Sprint@https://sprint.example.test/board");
                const auto fleet = d.find("Fleet@http://fleet.example.test:8080/");
                return sprint != std::string::npos && fleet != std::string::npos && sprint < fleet;
            }),
            "the script reads the dashboards in order");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_sync_facts_live(argv[1]);
        std::cout << "desktop sync facts: the window's Starlark reads synced facts live: 10/10 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
