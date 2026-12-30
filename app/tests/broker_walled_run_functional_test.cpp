// Row 1.12 (t-sp-ssh-github), functional: nexus_github through the real walled runner backend (real processes, a
// real clock), as the broker's own run for the admin's seat. A stand-in gh (a shell script) prints the token it was given and its arguments;
// the answer must hold the runner's redaction, never the token, and a gh that outlives its own timeoutSeconds must
// be stopped and answered with v1's words. Every wait here is bounded. POSIX only (registered so in CMake).
#include "app/broker/mcp_server.h"
#include "app/engine/broker_walled_run.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace nexus::app;
using namespace nexus::app::broker;
using nexus::core::platform::Status;

namespace {

int g_failures = 0;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                                 \
        }                                                                                 \
    } while (0)

bool contains(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

// No OS wall here (app_engine_broker_run_functional_test runs the real one): a broker run's argv passes as it is,
// and a seat run is refused, so only BrokerOwned can run.
class PassThroughBrokerWall final : public engine::SeatWallBuilder {
public:
    Status wrap_seat_argv(const engine::SeatWallRequest&, std::vector<std::string>&, std::vector<std::string>&,
                          std::vector<int>&) const override {
        return Status{nexus::core::platform::Code::invalid, 0, "no seat wall in this test"};
    }
    Status wrap_broker_argv(const engine::BrokerWallRequest&, std::vector<std::string>&, std::vector<std::string>&,
                            std::vector<int>&) const override {
        return Status{};
    }
};

const char* const kToken = "fixture-functional-gh-credential-51d0";

std::uint64_t steady_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

std::string reply_text(const std::string& rpc_reply, bool& is_error) {
    JsonValue doc;
    std::string why;
    is_error = false;
    if (!parse_json(rpc_reply, doc, why)) return {};
    const JsonValue* res = doc.find("result");
    if (res == nullptr) return {};
    res->get_bool("isError", is_error);
    const JsonValue* content = res->find("content");
    if (content == nullptr || !content->is_array() || content->array_val.empty()) return {};
    std::string txt;
    content->array_val[0].get_string("text", txt);
    return txt;
}

}  // namespace

int main() {
    std::error_code ec;
    const fs::path base = fs::current_path() / ("bwr_" + std::to_string(::getpid()));
    fs::remove_all(base, ec);
    const fs::path gh_dir = base / "broker" / "gh";
    const fs::path bin = base / "bin";
    const fs::path work = base / "state" / "work" / "ada";
    for (const fs::path& p : {gh_dir, bin, work}) fs::create_directories(p, ec);
    (void)::chmod(base.c_str(), 0700);
    (void)::chmod((base / "broker").c_str(), 0700);
    (void)::chmod(gh_dir.c_str(), 0700);
    {
        std::ofstream f(bin / "gh");
        f << "#!/bin/sh\n"
             "[ -n \"$GH_TOKEN\" ] && echo 'the token is in the environment'\n"
             "GH_TOKEN=$(sed -n 's/.*oauth_token: \"\\(.*\\)\"/\\1/p' \"$GH_CONFIG_DIR/hosts.yml\")\n"
             "printf 'tok:%s\\n' \"$GH_TOKEN\"\n"
             "printf 'args:%s\\n' \"$*\"\n"
             "printf 'err:%s\\n' \"$GH_TOKEN\" >&2\n"
             "if [ \"$1\" = run ]; then exec sleep 30; fi\n";
    }
    (void)::chmod((bin / "gh").c_str(), 0755);

    engine::AsyncJobCoordinator coord(false);
    CHECK(coord.open_wakeup().ok());
    const engine::AsyncConnectionTag conn = coord.open_connection(3);
    PassThroughBrokerWall wall;
    engine::WalledRunnerConfig wcfg;
    wcfg.state_dir = (base / "state").string();
    wcfg.wall_builder = &wall;
    wcfg.backend = engine::make_os_walled_process_backend();
    wcfg.clock_ms = steady_ms;
    wcfg.broker_root = (base / "broker").string();
    const std::string work_s = work.string();
    wcfg.seat_lookup = [work_s](std::string_view ai, engine::AsyncConnectionTag) -> std::optional<engine::WalledSeatConfig> {
        if (ai != "ada") return std::nullopt;
        engine::WalledSeatConfig sc;
        sc.seat_name = "ada";
        sc.session_id = "s-ada";
        sc.is_admin = true;
        sc.rw_roots = {work_s};
        return sc;
    };
    auto runner = std::make_unique<engine::WalledProcessRunner>(coord, std::move(wcfg));

    BrokerConfig cfg;
    cfg.directory.owner = "pat";
    cfg.directory.github_config_dir = gh_dir.string();
    cfg.directory.github_program = (bin / "gh").string();
    cfg.inherited_env = {"PATH=/usr/bin:/bin"};
    cfg.broker_run = [&](const CallerContext& caller, const BrokerRunPlan& plan, BrokerRunDone done, std::string& why) {
        const engine::BrokerSecretLookup lookup = [](std::string_view name, vault::SecretBytes& out, std::string&) {
            if (name != "GH_TOKEN") return false;
            out.assign_utf8(kToken);
            return true;
        };
        return engine::submit_broker_run(*runner, conn, caller, plan, lookup, std::move(done), why, nullptr);
    };
    McpServer srv(std::move(cfg));
    CallerContext ada;
    ada.ai_name = "ada";
    ada.owner = "pat";
    ada.workspace_org = "robotgamedevelopers";
    ada.session_id = "s-ada";

    auto call = [&](int id, const std::string& args, std::uint64_t bound_ms) -> std::optional<std::string> {
        std::optional<std::string> late;
        const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                                ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_github\",\"arguments\":" +
                                args + "}}";
        const std::string now = srv.handle_json(ada, rpc, [&late](std::string s) { late = std::move(s); });
        if (!now.empty()) return now;
        const std::uint64_t until = steady_ms() + bound_ms;
        while (!late.has_value() && steady_ms() < until) {
            coord.wait_for_wakeup(10);
            (void)coord.check_deadlines(steady_ms());
            (void)coord.drain_completions();
            (void)runner->drain_stream_chunks();
        }
        return late;
    };

    bool is_err = false;
    const auto first = call(1, R"({"args":["pr","view","7","--repo","robotgamedevelopers/nexus"]})", 20000);
    CHECK(first.has_value());
    const std::string text = reply_text(first.value_or(""), is_err);
    CHECK(!is_err);
    CHECK(contains(text, "tok:<GH_TOKEN>") && !contains(text, "in the environment"));
    CHECK(contains(text, "err:<GH_TOKEN>"));
    CHECK(contains(text, "args:pr view 7 --repo robotgamedevelopers/nexus"));
    CHECK(!contains(first.value_or(""), kToken));

    const std::uint64_t t0 = steady_ms();
    const auto slow = call(2, R"({"args":["run","watch","9","--repo","robotgamedevelopers/nexus"],"timeoutSeconds":1})",
                           20000);
    CHECK(slow.has_value());
    const std::string slow_text = reply_text(slow.value_or(""), is_err);
    CHECK(is_err);
    CHECK(contains(slow_text, "Timed out after 1 s (the limit), killed: nexus_github run watch"));
    CHECK(steady_ms() - t0 < 15000);
    CHECK(!contains(slow.value_or(""), kToken));

    coord.shutdown();
    runner.reset();
    fs::remove_all(base, ec);
    if (g_failures != 0) {
        std::fprintf(stderr, "broker_walled_run_functional_test: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("broker walled run functional ok\n");
    return 0;
}
