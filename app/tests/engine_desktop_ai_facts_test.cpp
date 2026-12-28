// PORT.md piece D2: what the server knows of each AI reaches the window's Starlark, through the real engine, ServerSync
// and WindowSync with no record written by the test: the accounts linked to it and which needs a sign-in, whether it
// can run with its reason and fix in words a script gives, and the change of each while nexus runs.
#include "desktop_test_harness.h"
#include "app/sync/ai_info.h"

#include <cerrno>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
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

constexpr char kProbe[] = "scripts/views/ai_facts_probe.star";
constexpr char kWords[] = "scripts/views/ai_readiness.star";

struct Files final : engine::AiFileLook {
    int dir = 0;
    int listable(const std::string& path) override {
        return fs::path(path).filename() == "beta" ? dir : 0;
    }
    int executable(const std::string&) override { return 0; }
    engine::AiPlace place(const std::string&) override { return engine::AiPlace::Ordinary; }
    engine::AiGrant privacy(const std::string&, engine::AiPlace) override { return engine::AiGrant::Granted; }
    bool mac() const override { return false; }
};

std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

std::string call(Desktop& desktop, const char* fn) {
    const auto result = desktop.window().call_view(kProbe, fn);
    if (!result.ok) throw std::runtime_error(std::string(fn) + " failed: " + result.error);
    return result.result_json;
}

bool has(const std::string& json, std::string_view needle) { return json.find(needle) != std::string::npos; }

void test_ai_facts(const char* repo_root) {
    Scratch state("nexus-ai-facts");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"beta","accounts":["spare","fixture"],"admin":true},{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    write_fixture(state.path / "nexus-config" / "accounts.json",
                  R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription","label":"Main"},{"name":"spare","provider":"claude","billing":"subscription","label":"Spare","email":"pat@example.test"}]})");
    const fs::path game = state.path / "game-copy";
    fs::create_directories(game);
    fs::copy(fs::path(repo_root) / "scripts", game / "scripts", fs::copy_options::recursive);
    write_fixture(game / kProbe,
                  "load(\"scripts/views/ai_readiness.star\", \"ai_ready_reason\", \"ai_ready_fix\")\n"
                  "def _ais():\n"
                  "    return sorted([r[\"facts\"] for r in sync_facts(\"ai_info\")], key = lambda f: f[\"order\"])\n"
                  "def names():\n"
                  "    return [f[\"ai\"] + \"/\" + str(f[\"can_auto_account\"]) for f in _ais()]\n"
                  "def accounts():\n"
                  "    return [f[\"ai\"] + \":\" + a[\"name\"] + \"/\" + a[\"label\"] + \"/\" + a[\"email\"] + \"/\" + "
                  "str(a[\"needs_sign_in\"]) for f in _ais() for a in f[\"accounts\"]]\n"
                  "def ready():\n"
                  "    return [f[\"ai\"] + \"=\" + f[\"readiness\"] for f in _ais()]\n"
                  "def reasons():\n"
                  "    return [ai_ready_reason(f) + \"|\" + ai_ready_fix(f) for f in _ais()]\n");

    PerSessionMockHost host([](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha" || line.find("Say hello") == std::string_view::npos) return {};
        drivers::proto::Text text;
        text.turn = 1;
        text.delta = "Hello.";
        return {drivers::proto::encode_driver_message(text)};
    });
    auto files = std::make_shared<Files>();
    files->dir = ENOENT;
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = game.string();
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8f5";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.ai_file_look_override = files;
    config.local_roster_window = true;
    config.login_reaches_drivers = false;   // no secret is asked for here: its dialog, over the composer, has its own tests

    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
    // Before any check nothing is claimed.
    for (const auto& rec : server.store().list(sync::kKindAiInfo)) {
        sync::AiInfoRecord info;
        require(sync::decode_ai_info_record(rec.value, info) && info.readiness == sync::AiReadiness::Unknown,
                "an AI not checked yet is unknown");
    }
    Desktop desktop(server, config);

    // 1. The AIs in ais.json's order, their accounts in link order, and who may pick an account by itself.
    require(desktop.pump_until([&] { return call(desktop, "names") == R"(["beta/True","alpha/False"])"; }),
            "the AIs in ais.json's order, beta with two subscriptions to pick from");
    require(call(desktop, "accounts") ==
                R"(["beta:spare/Spare/pat@example.test/False","beta:fixture/Main//False","alpha:fixture/Main//False"])",
            "each AI's accounts in link order, none known signed out");

    // 2. Beta's directory is missing: not ready, with v1's words. Alpha has nothing in its way and has not answered.
    require(desktop.pump_until([&] { return call(desktop, "ready") == R"(["beta=not_ready","alpha=unknown"])"; }),
            "beta is not ready, alpha unproven");
    require(has(call(desktop, "reasons"), "beta's directory ") && has(call(desktop, "reasons"), " does not exist.") &&
                has(call(desktop, "reasons"), "Create it (`mkdir -p "),
            "the reason and the fix are words the script gives");
    const auto version = [&] {
        const auto rec = server.store().get(sync::kKindAiInfo, "beta");
        return rec ? rec->version : 0u;
    };
    const auto before = version();
    desktop.pump(16);
    require(before != 0 && version() == before, "idle ticks write nothing");

    // 3. The directory comes back, which no one can see: found at the recheck, half a minute on.
    files->dir = 0;
    desktop.pump(16);
    require(has(call(desktop, "ready"), "beta=not_ready"), "not looked at again before its time");
    clock.advance(sync::kNotReadyRecheckMs + 1);
    require(desktop.pump_until([&] { return has(call(desktop, "ready"), "beta=unknown"); }), "the recheck found it");

    // 4. Alpha answers a turn: it can run.
    const auto alpha = desktop.tab("alpha");
    {
        // The Mock harness, so that its provider's refusal can be said below.
        auto mock = server.drivers().session(std::to_string(alpha.session_id))->config;
        mock.harness = drivers::Harness::Mock;
        require(server.drivers().create_or_update_session(std::move(mock)).is_ok(), "alpha runs the Mock harness");
    }
    desktop.type_and_submit(alpha, "Say hello");
    require(desktop.pump_until([&] { return has(call(desktop, "ready"), "alpha=ready"); }), "alpha answered: ready");

    // 5. Its provider refuses the login: the account needs a sign-in wherever it is linked, and alpha is not ready.
    drivers::proto::Error refused;
    refused.turn = 1;
    refused.code = drivers::proto::ErrorCode::NoCredential;
    refused.cause = "refused";
    host.enqueue_stdout("alpha", drivers::proto::encode_driver_message(refused));
    require(desktop.pump_until([&] { return has(call(desktop, "accounts"), "alpha:fixture/Main//True"); }),
            "the refused account needs a sign-in");
    require(has(call(desktop, "accounts"), "beta:fixture/Main//True") &&
                has(call(desktop, "accounts"), "beta:spare/Spare/pat@example.test/False"),
            "for every AI it is linked to, and no other account");
    require(desktop.pump_until([&] {
                return has(call(desktop, "reasons"), "alpha's account fixture is not signed in.");
            }),
            "alpha is not ready, saying so");

    // 6. The hold is lifted with no answer (/restart does so): that says nothing of the login, so the account still
    //    needs its sign-in, until it signs in; alpha is then not shown ready on what it proved before the refusal.
    const std::string alpha_sid = std::to_string(alpha.session_id);
    require(server.drivers().resume_after_sign_in(alpha_sid, clock.now_ms()).is_ok(), "alpha's hold is lifted");
    desktop.pump(16);
    require(has(call(desktop, "accounts"), "alpha:fixture/Main//True"), "a hold lifted is no sign-in");
    server.ai_facts().signed_in("fixture");
    require(desktop.pump_until([&] { return has(call(desktop, "accounts"), "alpha:fixture/Main//False"); }),
            "nothing says the account is signed out any more");
    require(has(call(desktop, "ready"), "alpha=unknown"), "and nothing says alpha can run until it answers");
    drivers::proto::Error again = refused;
    again.turn = 2;
    desktop.type_and_submit(alpha, "And now?");
    host.enqueue_stdout("alpha", drivers::proto::encode_driver_message(again));
    require(desktop.pump_until([&] {
                return has(call(desktop, "reasons"), "alpha's account fixture is not signed in.");
            }),
            "refused again: not ready again");

    // 7. The words change while nexus runs.
    const fs::path words = game / kWords;
    std::string text = read(words);
    const std::string was = " is not signed in.\"";
    const auto at = text.find(was);
    require(at != std::string::npos, "the sentence is in the script");
    text.replace(at, was.size(), " wants its person.\"");
    const std::string tested = "\"ada's account work is not signed in.\"";
    const auto test_at = text.find(tested);
    require(test_at != std::string::npos, "and in its test");
    text.replace(test_at, tested.size(), "\"ada's account work wants its person.\"");
    const auto stamp = fs::last_write_time(words);
    write_fixture(words, text);
    fs::last_write_time(words, stamp + std::chrono::seconds(2));
    bool changed = false;
    const auto reload = desktop.window().reload_starlark_if_changed(&changed);
    require(changed && reload.ok, "the edited words loaded with no restart");
    require(has(call(desktop, "reasons"), "alpha's account fixture wants its person."), "the next read has the new words");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_ai_facts(argv[1]);
        std::cout << "desktop AI facts: 7/7 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
