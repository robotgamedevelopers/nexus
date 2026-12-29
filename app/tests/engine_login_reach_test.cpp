// A Grok login refused while the machine has no network, through the engine: the provider's host is asked on the job
// coordinator, the account stays signed in, and the cut turn goes on when the network is back, with nobody typing. A
// stand-in process host and network; no socket, no thread, no real time.
#include "app/drivers/json.h"
#include "app/engine/async_jobs.h"
#include "app/engine/engine.h"
#include "app/outbound/tests/check.h"

#include <filesystem>
#include <fstream>
#include <memory>

namespace {

namespace fs = std::filesystem;
namespace drv = nexus::app::drivers;
using namespace nexus::app;

struct Rig {
    fs::path base = fs::absolute("login-reach-state");
    fs::path state = base / "state";  // the programs are beside it: a walled driver runs none from inside it
    bus::ManualClock clock;
    drv::MockProcessHost host;
    std::string network = "no DNS answer";  // empty: up
    std::vector<std::string> asked;
    bool login_good = false;
    std::unique_ptr<engine::UnifiedServerEngine> eng;

    Rig() {
        fs::remove_all(base);
        fs::create_directories(state / "nexus-config");
        fs::create_directories(base / "bin");
        for (const char* p : {"grok", "nexus-wall-exec"}) {
            std::ofstream(base / "bin" / p) << "#!/bin/sh\nexit 0\n";
            fs::permissions(base / "bin" / p, fs::perms::owner_all);
        }
        std::ofstream(state / "nexus-config/accounts.json")
            << R"({"version":3,"owner":"pat","accounts":[{"name":"x","provider":"grok","billing":"subscription"}]})";
        std::ofstream(state / "nexus-config/ais.json")
            << R"({"version":2,"ais":[{"name":"bo","accounts":["x"],"admin":true}]})";
        host.set_reply_handler([this](std::string_view line) -> std::vector<std::string> {
            drv::JsonValue doc;
            if (!drv::parse_json(line, doc).is_ok()) return {};
            const std::string method = doc.get_str("method").value_or("");
            const std::string head = R"({"jsonrpc":"2.0","id":)" + std::to_string(doc.get_u64("id").value_or(0)) + ",";
            if (method == "initialize") return {head + R"("result":{"protocolVersion":1,"authMethods":[]}})"};
            if (method == "session/new" || method == "session/load") {
                return {head + (login_good ? R"("result":{"sessionId":"vend"}})"
                                           : R"("error":{"code":-32000,"message":"Authentication required"}})")};
            }
            return {};
        });
        clock.set(1'800'000'000'000ULL);
        engine::EngineConfig cfg;
        cfg.state_dir = state.string();
        cfg.driver_process_host_override = &host;
        cfg.clock_override = &clock;
        cfg.async_jobs_manual_executor = true;
        cfg.wall_exec_bin = (base / "bin/nexus-wall-exec").string();
        cfg.login_reach_override = [this](const std::string& name) {
            asked.push_back(name);
            return network;
        };
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const auto st = eng->open();
        CHECK_MSG(st.ok(), st.what);
        drv::SessionConfig scfg;
        scfg.session_id = "7";
        scfg.ai_name = "bo";
        scfg.harness = drv::Harness::Grok;
        scfg.account = "x";
        scfg.binary = (base / "bin/grok").string();
        scfg.account_home = (state / "harness/grok/bo").string();
        scfg.project_dir = (state / "work/bo").string();
        fs::create_directories(scfg.account_home);
        fs::create_directories(scfg.project_dir);
        CHECK(eng->drivers().create_or_update_session(scfg).is_ok());
    }
    ~Rig() {
        if (eng) eng->close();
        std::error_code ec;
        fs::remove_all(base, ec);
    }
    const drv::SessionSnapshot& snap() { return *eng->drivers().session("7"); }
    void look(std::uint64_t later) {
        clock.set(clock.now_ms() + later);
        for (int i = 0; i < 4; ++i) (void)eng->tick_bus();
        while (eng->shared_async_jobs()->run_next_manual_work()) {}
        (void)eng->drain_async_completions();
    }
};

}  // namespace

int main() {
    {
        Rig r;
        CHECK(r.eng->drivers().submit_prompt("7", "hello", nullptr, false, r.clock.now_ms()).is_ok());
        r.look(100);
        CHECK((r.asked == std::vector<std::string>{"auth.x.ai"}));
        CHECK(!r.snap().sign_in_held && !r.eng->drivers().account_signed_out("x"));
        CHECK(r.snap().last_error_message.find("Can't reach xAI (auth.x.ai: no DNS answer)") == 0);
        const std::size_t starts = r.host.spawned_specs().size();
        r.look(6000);
        CHECK(r.asked.size() == 2 && r.host.spawned_specs().size() == starts);
        r.network.clear();
        r.login_good = true;
        r.look(31000);
        CHECK(r.asked.size() == 3);
        r.look(100);
        CHECK(r.host.spawned_specs().size() == starts + 1 && r.snap().open_turn != 0);
        CHECK(!r.snap().last_turn_errored);
    }
    {
        Rig r;
        r.network.clear();
        CHECK(r.eng->drivers().submit_prompt("7", "hello", nullptr, false, r.clock.now_ms()).is_ok());
        r.look(100);
        CHECK(r.asked.size() == 1);
        CHECK(r.snap().sign_in_held && r.eng->drivers().account_signed_out("x"));
    }
    {
        // Another AI's message meanwhile (the bus asks for a driver at every pass): none is started until the network is
        // back, and then one is, with nothing queued in the session.
        Rig r;
        CHECK(r.eng->drivers().start_for_message("7").is_ok());
        r.look(100);
        const std::size_t starts = r.host.spawned_specs().size();
        for (int i = 0; i < 10; ++i) {
            CHECK(r.eng->drivers().start_for_message("7").is_ok());
            CHECK(r.eng->drivers().driver_not_ready("7"));
            r.look(1000);
        }
        CHECK(r.host.spawned_specs().size() == starts && r.snap().failed_starts == 0);
        r.network.clear();
        r.login_good = true;
        r.look(121000);
        r.look(100);
        CHECK(r.host.spawned_specs().size() == starts + 1 && r.snap().driver_alive);
    }
    {
        // A /restart during it has not failed: it is ready when its driver could sign in.
        Rig r;
        std::string answer;
        CHECK(r.eng->drivers().restart_driver("7", r.clock.now_ms(), &answer).is_ok());
        r.look(100);
        CHECK(r.asked.size() == 1 && r.snap().stopped_by_person);
        CHECK(r.eng->drivers().start_waits("7"));
        r.network.clear();
        r.login_good = true;
        r.look(6000);
        r.look(100);
        CHECK(r.snap().driver_alive && r.snap().await_person && !r.snap().stopped_by_person);
    }
    {
        // Stopped by the person while it boots: the network coming back starts nothing.
        Rig r;
        CHECK(r.eng->drivers().submit_prompt("7", "hello", nullptr, false, r.clock.now_ms()).is_ok());
        CHECK(r.eng->drivers().blank_slate("7").is_ok());
        r.look(100);
        const std::size_t starts = r.host.spawned_specs().size();
        CHECK(starts == 1 && !r.eng->drivers().start_waits("7"));
        r.network.clear();
        r.login_good = true;
        r.look(6000);
        r.look(100);
        CHECK(r.host.spawned_specs().size() == starts && r.snap().stopped_by_person);
        CHECK(r.eng->drivers().submit_prompt("7", "again", nullptr, false, r.clock.now_ms()).is_ok());
        r.look(100);
        CHECK(r.host.spawned_specs().size() == starts + 1 && r.snap().open_turn != 0);
    }
    {
        // And one whose login is really lost fails, and says so.
        Rig r;
        r.network.clear();
        std::string answer;
        CHECK(r.eng->drivers().restart_driver("7", r.clock.now_ms(), &answer).is_ok());
        r.look(100);
        CHECK(r.snap().sign_in_held && r.snap().stopped_by_person && !r.eng->drivers().start_waits("7"));
        CHECK(!r.snap().transcript.empty() &&
              r.snap().transcript.back().text.find("Authentication required") != std::string::npos);
    }
    return check::finish("engine_login_reach_test");
}
