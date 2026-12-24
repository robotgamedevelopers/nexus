// PORT.md piece D2, for W6's pickers: the models a harness offers and an AI's archived sessions reach the window's
// Starlark, through the real engine, ServerSync and WindowSync with no record written by the test.
#include "desktop_test_harness.h"
#include "app/sync/picker_info.h"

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

constexpr char kProbe[] = "scripts/views/picker_facts_probe.star";

std::string call(Desktop& desktop, const char* fn) {
    const auto result = desktop.window().call_view(kProbe, fn);
    if (!result.ok) throw std::runtime_error(std::string(fn) + " failed: " + result.error);
    return result.result_json;
}

void test_picker_facts(const char* repo_root) {
    Scratch state("nexus-picker-facts");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");
    const fs::path game = state.path / "game-copy";
    fs::create_directories(game);
    fs::copy(fs::path(repo_root) / "scripts", game / "scripts", fs::copy_options::recursive);
    write_fixture(game / kProbe,
                  "def catalogs():\n"
                  "    return [r[\"facts\"] for r in sync_facts(\"model_catalog\")]\n"
                  "def archived():\n"
                  "    return [[f[\"ai\"], f[\"name\"]] for f in sorted([r[\"facts\"] for r in sync_facts(\"archived_session\")], "
                  "key = lambda f: -f[\"session_id\"])]\n");

    // Alpha's Claude names its models in its answer to initialize.
    PerSessionMockHost host([](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        const auto at = line.find("\"init-");
        if (seat != "alpha" || line.find("\"initialize\"") == std::string_view::npos || at == std::string_view::npos) return {};
        const std::string id(line.substr(at + 1, line.find('"', at + 1) - at - 1));
        return {R"({"type":"control_response","response":{"subtype":"success","request_id":")" + id +
                R"(","response":{"models":[{"value":"default","resolvedModel":"claude-opus-5-6"},)"
                R"({"value":"opus","resolvedModel":"claude-opus-5-6","supportedEffortLevels":["low","high"]},)"
                R"({"value":"claude-fable-5-2[1m]","resolvedModel":"claude-fable-5-2","displayName":"Fable"}]}}})"};
    });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = game.string();
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8f7";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    const std::string catalog =
        R"([{"account":"fixture","contexts":{},"default_efforts":{},"harness":"claude","models":{"fable":[],"opus":["low","high"]},)"
        R"("order":["opus","fable"],"resolved":{"fable":"claude-fable-5-2","opus":"claude-opus-5-6"}}])";
    std::uint64_t named = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);
        require(call(desktop, "catalogs") == "[]" && call(desktop, "archived") == "[]", "nothing known at first");

        // 1. The catalog, in the shape the picker reads, from the driver's own answer.
        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        desktop.type_and_submit(alpha, "Tidy the attic\nand the cellar");
        require(desktop.pump_until([&] { return call(desktop, "catalogs") != "[]"; }), "a catalog reached the window");
        const std::string got = call(desktop, "catalogs");
        require(got == catalog, ("the catalog in the shape the picker reads: " + got).c_str());
        require(sync::read_replicated_model_catalog(*desktop.window_sync(), "claude", "fixture").has_value() &&
                    !sync::read_replicated_model_catalog(*desktop.window_sync(), "claude", "other").has_value(),
                "a session finds the catalog of its own harness and account");

        // 2. A typed /model or /effort is judged by it: a choice is set without a word, anything else says the choices.
        const auto snap = [&] { return server.drivers().session(std::to_string(alpha.session_id)); };
        const auto entries = [&] { return snap()->transcript.size(); };
        const auto quiet = entries();
        desktop.type_and_submit(alpha, "/model claude-fable-5-2");
        require(snap()->config.model == "fable" && entries() == quiet, "a full id sets the name it stands for, unsaid");
        desktop.type_and_submit(alpha, "/model opus low");
        require(snap()->config.model == "opus" && snap()->config.effort == "low" && entries() == quiet, "both at once");
        desktop.type_and_submit(alpha, "/model opus");
        require(snap()->config.effort == "low", "the same model keeps its effort");
        desktop.type_and_submit(alpha, "/model fable");
        require(snap()->config.model == "fable" && snap()->config.effort.empty() && entries() == quiet,
                "another model does not keep the effort of the one before");
        desktop.type_and_submit(alpha, "/model opus low");
        desktop.type_and_submit(alpha, "/effort medium");
        require(snap()->config.effort == "low" && entries() == quiet + 1 &&
                    snap()->transcript.back().text.find("Unknown effort level for opus") == 0,
                "a level the model does not have changes nothing and is answered with the choices");
        desktop.type_and_submit(alpha, "/model banana");
        require(snap()->config.model == "opus" && snap()->transcript.back().text.find("Unknown model") == 0, "nor a model");
        desktop.type_and_submit(alpha, "/model");
        require(snap()->transcript.back().text.find("**Models**") == 0 &&
                    snap()->transcript.back().text.find("(current)") != std::string::npos,
                "alone, it names the choices");

        // 3. Archived sessions: listed once archived, by the name each has or its first prompt gives; none for one that
        //    has neither.
        named = alpha.session_id;
        require(server.bus().archive_session(alpha.session_id).ok, "archive alpha's session");
        require(desktop.pump_until([&] { return call(desktop, "archived") == R"([["alpha","Tidy the attic"]])"; }),
                ("alpha's session is listed, named from its first prompt: " + call(desktop, "archived")).c_str());
        require(server.bus().archive_session(beta.session_id).ok, "archive beta's session");
        require(desktop.pump_until([&] { return call(desktop, "archived").find(R"(["beta",""])") != std::string::npos; }),
                "one never spoken in has no name");
        const auto rows = sync::read_replicated_archived_sessions(*desktop.window_sync(), "alpha");
        require(rows.size() == 1 && rows[0].session_id == named, "and each AI's are its own");
        const auto version = [&] {
            const auto rec = server.store().get(sync::kKindArchivedSession, std::to_string(named));
            return rec ? rec->version : 0u;
        };
        const auto before = version();
        desktop.pump(16);
        require(before != 0 && version() == before, "idle ticks write nothing");
        server.close();
    }
    // 4. A restarted server shows both, with no driver started.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("restarted server: " + opening.what);
        Desktop desktop(server, config);
        require(call(desktop, "catalogs") == catalog, "the catalog outlives the server");
        require(sync::read_replicated_archived_sessions(*desktop.window_sync(), "alpha").size() == 1,
                "and so do the archived sessions");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_picker_facts(argv[1]);
        std::cout << "desktop picker facts: the catalog and the archived sessions reach the window: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
